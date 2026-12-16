import enum
import hmac
import json
import os
import re
import secrets
import shutil
import socket
import sys
import tempfile
import threading
import time
import traceback

from base_plugin import BasePlugin

_PLUGIN_ID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")
_WIN_RESERVED_NAMES = frozenset({
    "CON", "PRN", "AUX", "NUL",
    "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
    "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
})


def _log(text):
    try:
        import extera_host
        extera_host.log("[dev_server] %s" % text)
    except Exception:
        pass


def _on_main(fn, timeout=30.0):
    done = threading.Event()
    box = {}

    def run():
        try:
            box["value"] = fn()
        except Exception as error:
            box["error"] = error
        finally:
            done.set()
    try:
        _extera = sys.modules["_extera"]
        _extera.run_on_main(run, 0)
    except Exception:
        run()
    if not done.wait(timeout):
        raise TimeoutError("main thread did not respond")
    if "error" in box:
        raise box["error"]
    return box.get("value")


def _require_host():
    try:
        import extera_host
        owner = extera_host.current_plugin_id()
    except Exception:
        owner = None
    if owner:
        raise PermissionError("dev server can be controlled only by MawGram, not by plugin %s" % owner)


def validate_plugin_id(plugin_id):
    if not isinstance(plugin_id, str):
        raise ValueError("plugin_id must be a string")
    if not plugin_id or len(plugin_id) > 64:
        raise ValueError("invalid plugin_id length")
    if "\x00" in plugin_id or "/" in plugin_id or "\\" in plugin_id or ":" in plugin_id or ".." in plugin_id:
        raise ValueError("invalid characters in plugin_id")
    if os.path.isabs(plugin_id) or os.path.basename(plugin_id) != plugin_id:
        raise ValueError("plugin_id must be a plain identifier, not a path")
    if not _PLUGIN_ID_RE.match(plugin_id):
        raise ValueError("plugin_id contains disallowed characters")
    stem = plugin_id.split(".", 1)[0].upper()
    if stem in _WIN_RESERVED_NAMES:
        raise ValueError("plugin_id uses a reserved system name")
    return plugin_id


def _validate_port(port):
    try:
        value = int(port)
    except (TypeError, ValueError):
        raise ValueError("invalid port")
    if value < 1 or value > 65535:
        raise ValueError("port must be between 1 and 65535")
    return value


def _token_file_path():
    try:
        import extera_host
        base_dir = getattr(extera_host, "_settings_dir", None) or getattr(extera_host, "_files_dir", None)
        if base_dir and os.path.isdir(base_dir):
            return os.path.join(base_dir, "dev_server.token")
    except Exception:
        pass
    return None


def _write_token_file(token):
    path = _token_file_path()
    if not path:
        return None
    try:
        flags = os.O_WRONLY | os.O_CREAT | os.O_TRUNC
        if hasattr(os, "O_NOFOLLOW"):
            flags |= os.O_NOFOLLOW
        fd = os.open(path, flags, 0o600)
        with os.fdopen(fd, "w", encoding="utf-8") as handle:
            handle.write(token)
            handle.flush()
            os.fsync(handle.fileno())
        if os.name != "nt":
            try:
                os.chmod(path, 0o600)
            except OSError:
                pass
        return path
    except Exception as error:
        _log("Failed to write dev server token file: %r" % (error,))
        return None


def _remove_token_file():
    path = _token_file_path()
    if not path:
        return
    try:
        if os.path.exists(path):
            os.remove(path)
    except Exception:
        pass


# Types

class DebuggerPlatform(enum.Enum):
    PyCharm = "pycharm"
    VSCode = "vscode"


class Callback:
    def __init__(self, fn):
        self._fn = fn

    def run(self, arg=None):
        if self._fn is not None:
            self._fn(arg)


class DebuggerEventListener(BasePlugin):
    def __init__(self, host, port, platform):
        super().__init__()
        self.id = "__dev_server_debugger__"
        self.name = "Debugger"
        self.enabled = True
        self.initialized = True
        self.host = host
        self.port = port
        self.platform = platform

    def on_app_event(self, event_type):
        if str(getattr(event_type, "value", event_type)) == "resume" and not DevServer._active_debugging:
            DevServer.setup_remote_debugging(self.host, self.port, self.platform)


# Server

class DevServer:
    DEFAULT_HOST = "127.0.0.1"
    DEFAULT_PORT = 42690
    SOCKET_TIMEOUT = 1.0
    CLIENT_IDLE_TIMEOUT = 60.0
    BUFFER_SIZE = 65536
    MAX_BUFFER_BYTES = 5 * 1024 * 1024
    MAX_PLUGIN_CONTENT_BYTES = 4 * 1024 * 1024
    MAX_CLIENTS = 8
    MAX_AUTH_FAILURES = 5
    MAX_REQUESTS_PER_CLIENT = 1000
    PYCHARM_DEBUGGER_DIR = None

    _lock = threading.RLock()
    _server_socket = None
    _server_thread = None
    _is_running = False
    _active_debugging = False
    _active_platform = None
    _auth_token = None
    _clients = []

    @classmethod
    def get_auth_token(cls):
        _require_host()
        with cls._lock:
            return cls._auth_token

    @classmethod
    def start_server(cls, host=None, port=None):
        _require_host()
        with cls._lock:
            if cls._is_running and cls._server_thread is not None:
                return cls._server_thread
            host = str(host or cls.DEFAULT_HOST)
            if host not in ("127.0.0.1", "localhost", "::1"):
                raise ValueError("dev server listens only on the local address")
            port = _validate_port(port or cls.DEFAULT_PORT)
            server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            try:
                server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                server.bind(("127.0.0.1", port))
                server.listen(cls.MAX_CLIENTS)
                server.settimeout(cls.SOCKET_TIMEOUT)
            except Exception:
                try:
                    server.close()
                except Exception:
                    pass
                raise
            cls._auth_token = secrets.token_urlsafe(32)
            token_path = _write_token_file(cls._auth_token)
            cls._server_socket = server
            cls._is_running = True
            thread = threading.Thread(target=cls._server_thread_function, name="exd-dev-server", daemon=True)
            cls._server_thread = thread
            thread.start()
            if token_path:
                _log("Server listening on 127.0.0.1:%d (auth token written to %s)" % (port, token_path))
            else:
                _log("Server listening on 127.0.0.1:%d (auth token generated)" % port)
            return thread

    @classmethod
    def stop_server(cls):
        _require_host()
        with cls._lock:
            if not cls._is_running:
                return False
            cls._is_running = False
            cls._auth_token = None
            server, cls._server_socket = cls._server_socket, None
            clients = list(cls._clients)
            cls._clients = []
            thread, cls._server_thread = cls._server_thread, None
        _remove_token_file()
        try:
            if server is not None:
                server.close()
        except Exception as error:
            _log("Error closing server socket: %r" % (error,))
        for client in clients:
            cls._close_socket(client)
        if thread is not None and thread is not threading.current_thread():
            thread.join(timeout=3)
        return True

    @staticmethod
    def _close_socket(sock):
        try:
            sock.shutdown(socket.SHUT_RDWR)
        except Exception:
            pass
        try:
            sock.close()
        except Exception:
            pass

    @classmethod
    def _server_thread_function(cls):
        while True:
            with cls._lock:
                if not cls._is_running:
                    break
                server = cls._server_socket
            if server is None:
                break
            try:
                client, address = server.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            if address[0] not in ("127.0.0.1", "::1"):
                cls._close_socket(client)
                continue
            with cls._lock:
                if not cls._is_running or len(cls._clients) >= cls.MAX_CLIENTS:
                    cls._close_socket(client)
                    continue
                cls._clients.append(client)
            _log("Accepted connection from %s:%s" % address[:2])
            threading.Thread(target=cls._handle_client, args=(client,), daemon=True).start()

    @classmethod
    def _handle_client(cls, client):
        buffer = bytearray()
        client.settimeout(cls.SOCKET_TIMEOUT)
        last_activity = time.monotonic()
        auth_failures = 0
        request_count = 0
        try:
            while cls._is_running:
                if time.monotonic() - last_activity > cls.CLIENT_IDLE_TIMEOUT:
                    _log("Closing idle dev server connection")
                    break
                try:
                    data = client.recv(cls.BUFFER_SIZE)
                except socket.timeout:
                    continue
                if not data:
                    break
                last_activity = time.monotonic()
                if len(buffer) + len(data) > cls.MAX_BUFFER_BYTES:
                    cls._send(client, {"success": False, "error": "request too large"})
                    break
                buffer.extend(data)
                buffer, auth_failures, request_count, should_close = cls._process_buffer(
                    client, buffer, auth_failures, request_count)
                if should_close:
                    break
        except OSError:
            pass
        finally:
            with cls._lock:
                try:
                    cls._clients.remove(client)
                except ValueError:
                    pass
            cls._close_socket(client)

    @classmethod
    def _process_buffer(cls, client, buffer, auth_failures, request_count):
        try:
            text = buffer.decode("utf-8")
        except UnicodeDecodeError as err:
            # Allow incomplete multi-byte UTF-8 sequence at the very end of the buffer.
            if err.end == len(buffer) and (len(buffer) - err.start) < 4:
                return buffer, auth_failures, request_count, False
            cls._send(client, {"success": False, "error": "invalid utf-8 payload"})
            return bytearray(), auth_failures, request_count, True

        decoder = json.JSONDecoder()
        pos = 0
        should_close = False
        while pos < len(text):
            while pos < len(text) and text[pos].isspace():
                pos += 1
            if pos >= len(text):
                break
            try:
                obj, end = decoder.raw_decode(text, pos)
            except json.JSONDecodeError:
                break
            pos = end
            request_count += 1
            if request_count > cls.MAX_REQUESTS_PER_CLIENT:
                cls._send(client, {"success": False, "error": "request limit exceeded"})
                should_close = True
                break
            if not isinstance(obj, dict):
                cls._send(client, {"success": False, "error": "invalid message format"})
                continue
            response, auth_ok = cls._process_command(obj)
            cls._send(client, response)
            if not auth_ok:
                auth_failures += 1
                if auth_failures >= cls.MAX_AUTH_FAILURES:
                    should_close = True
                    break
        remaining = bytearray(text[pos:].encode("utf-8"))
        return remaining, auth_failures, request_count, should_close

    @staticmethod
    def _send(client, response):
        try:
            payload = (json.dumps(response, ensure_ascii=False) + "\n").encode("utf-8")
            client.sendall(payload)
        except Exception as error:
            _log("Error sending response: %r" % (error,))

    @classmethod
    def _verify_token(cls, message):
        with cls._lock:
            expected = cls._auth_token
        if not expected:
            return False
        provided = message.get("token")
        if provided is None:
            provided = message.get("auth_token")
        if not isinstance(provided, str) or not provided:
            return False
        return hmac.compare_digest(provided, expected)

    @classmethod
    def _process_command(cls, message):
        request_id = message.get("#", message.get("request_id"))
        if not cls._verify_token(message):
            return {"success": False, "error": "unauthorized", "#": request_id}, False

        command = message.get("@") if "@" in message else message.get("command")
        if not isinstance(command, str) or not command:
            return {"success": False, "error": "missing command", "#": request_id}, True

        handlers = {
            "ping": cls._handle_ping,
            "get_plugins": cls._handle_get_plugins,
            "write_plugin": cls._handle_write_plugin,
            "reload_plugin": cls._handle_reload_plugin,
            "enable_plugin": cls._handle_enable_plugin,
            "disable_plugin": cls._handle_disable_plugin,
            "remove_plugin": cls._handle_remove_plugin,
            "start_debugger": cls._handle_start_debugger,
            "stop_debugger": cls._handle_stop_debugger,
        }
        handler = handlers.get(command)
        if handler is None:
            result = {"success": False, "error": "unknown command: %s" % command}
        else:
            _log("Received command: %s" % command)
            try:
                result = handler(message) or {}
                result.setdefault("success", True)
            except Exception as error:
                _log(traceback.format_exc(limit=4))
                result = {"success": False, "error": str(error)}
        result["#"] = request_id
        return result, True

    # Commands

    @staticmethod
    def _get_plugins_map():
        import extera_host

        def collect():
            return {record.id: {"name": record.meta.get("name") or record.id,
                                "version": record.meta.get("version") or "",
                                "enabled": bool(extera_host.is_enabled(record.id)),
                                "active": record.instance is not None,
                                "path": record.path}
                    for record in list(extera_host._records.values())}
        return _on_main(collect)

    @classmethod
    def _handle_ping(cls, message):
        return {"pong": True}

    @classmethod
    def _handle_get_plugins(cls, message):
        return {"plugins": cls._get_plugins_map()}

    @classmethod
    def _handle_write_plugin(cls, message):
        plugin_id = validate_plugin_id(message.get("plugin_id"))
        content = message.get("content")
        if not isinstance(content, str):
            raise ValueError("plugin_id and content are required")
        encoded = content.encode("utf-8")
        if len(encoded) > cls.MAX_PLUGIN_CONTENT_BYTES:
            raise ValueError("plugin content exceeds maximum allowed size")

        import plugin_guard
        folder = tempfile.mkdtemp(prefix="exd_dev_")
        try:
            real_folder = os.path.realpath(folder)
            filename = plugin_id + ".plugin"
            candidate = os.path.join(real_folder, filename)
            real_path = os.path.realpath(candidate)
            if os.path.dirname(real_path) != real_folder \
                    or os.path.commonpath([real_folder, real_path]) != real_folder \
                    or os.path.islink(candidate):
                raise ValueError("resolved plugin path escapes temporary directory")

            flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL
            if hasattr(os, "O_NOFOLLOW"):
                flags |= os.O_NOFOLLOW
            fd = os.open(real_path, flags, 0o600)
            with os.fdopen(fd, "wb") as tmp_file:
                tmp_file.write(encoded)
                tmp_file.flush()
                os.fsync(tmp_file.fileno())
            _log("Plugin content written to temporary file: %s" % real_path)

            report = plugin_guard.scan(real_path)
            dangerous = [f for f in report.get("findings") or ()
                         if str(f.get("level")).upper() in ("CRITICAL", "HIGH")]
            if dangerous:
                raise PermissionError("blocked by PluginGuard: %s" % ", ".join(
                    str(f.get("rule", "?")) for f in dangerous))

            def activate():
                import extera_host
                info = extera_host._install({"path": real_path})
                try:
                    _extera = sys.modules["_extera"]
                    _extera.plugins_changed()
                except Exception:
                    pass
                return info

            info = _on_main(activate)
            _log("Plugin '%s' written successfully" % plugin_id)
            return {"plugin": info}
        finally:
            shutil.rmtree(folder, ignore_errors=True)

    @classmethod
    def _reload_plugin(cls, plugin_id):
        plugin_id = validate_plugin_id(plugin_id)
        import extera_host

        def reload():
            info = extera_host._reload({"id": plugin_id})
            if not info:
                raise LookupError("Cannot reload plugin '%s': not installed" % plugin_id)
            return info
        return _on_main(reload)

    @classmethod
    def _handle_reload_plugin(cls, message):
        plugin_id = validate_plugin_id(message.get("plugin_id"))
        info = cls._reload_plugin(plugin_id)
        _log("Plugin '%s' reloaded successfully." % plugin_id)
        return {"plugin": info}

    @classmethod
    def _set_enabled(cls, plugin_id, enabled):
        plugin_id = validate_plugin_id(plugin_id)
        import extera_host

        def apply():
            info = extera_host._set_enabled({"id": plugin_id, "enabled": bool(enabled)})
            try:
                _extera = sys.modules["_extera"]
                _extera.plugins_changed()
            except Exception:
                pass
            return info
        return {"plugin": _on_main(apply)}

    @classmethod
    def _handle_enable_plugin(cls, message):
        return cls._set_enabled(message.get("plugin_id"), True)

    @classmethod
    def _handle_disable_plugin(cls, message):
        return cls._set_enabled(message.get("plugin_id"), False)

    @classmethod
    def _handle_remove_plugin(cls, message):
        import extera_host
        plugin_id = validate_plugin_id(message.get("plugin_id"))

        def remove():
            removed = extera_host._delete({"id": plugin_id})
            try:
                _extera = sys.modules["_extera"]
                _extera.plugins_changed()
            except Exception:
                pass
            return removed
        return {"removed": bool(_on_main(remove))}

    @classmethod
    def _handle_start_debugger(cls, message):
        platform = DebuggerPlatform(str(message.get("platform") or "vscode"))
        host = str(message.get("host") or "127.0.0.1")
        port = _validate_port(message.get("port") or 5678)
        ok = cls.setup_remote_debugging(host, port, platform)
        return {"success": bool(ok)}

    @classmethod
    def _handle_stop_debugger(cls, message):
        platform = DebuggerPlatform(str(message.get("platform") or "vscode"))
        return {"success": bool(cls.stop_remote_debugging(platform))}

    # Debugging

    @classmethod
    def setup_remote_debugging(cls, host, port, platform):
        try:
            _require_host()
        except PermissionError as error:
            _log(str(error))
            return False
        platform = platform if isinstance(platform, DebuggerPlatform) else DebuggerPlatform(str(platform))
        host = str(host or "127.0.0.1")
        if host not in ("127.0.0.1", "localhost", "::1"):
            _log("Remote debugger is allowed only on the local address")
            return False
        try:
            port = _validate_port(port)
        except ValueError as error:
            _log(str(error))
            return False
        with cls._lock:
            try:
                if platform is DebuggerPlatform.VSCode:
                    import debugpy
                    debugpy.listen((host, port), in_process_debug_adapter=True)
                else:
                    import pydevd
                    pydevd.settrace(host, port=port, suspend=False, stdoutToServer=True,
                                    stderrToServer=True)
            except Exception as error:
                _log("Error setting up %s remote debugger: %r" % (platform.value, error))
                return False
            cls._active_debugging = True
            cls._active_platform = platform
        _log("Starting remote debugger on %s:%s, platform: %s" % (host, port, platform.value))
        return True

    @classmethod
    def stop_remote_debugging(cls, platform):
        try:
            _require_host()
        except PermissionError as error:
            _log(str(error))
            return False
        with cls._lock:
            if not cls._active_debugging:
                return False
            try:
                from debugpy._vendored.pydevd import pydevd
                pydevd.stoptrace()
            except Exception:
                try:
                    import pydevd
                    pydevd.stoptrace()
                except Exception as error:
                    _log("Error stopping remote debugger: %r" % (error,))
                    return False
            cls._active_debugging = False
            cls._active_platform = None
        return True
