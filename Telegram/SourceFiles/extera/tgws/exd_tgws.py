import os
import sys
import threading

BASE = os.path.dirname(os.path.abspath(__file__))
PY_ROOT = os.path.dirname(BASE)
SITE_PKGS = os.path.join(PY_ROOT, 'Lib', 'site-packages')
if os.name == 'nt' and hasattr(os, 'add_dll_directory'):
    for _d in (os.path.join(PY_ROOT, 'DLLs'), PY_ROOT):
        if os.path.isdir(_d):
            try:
                os.add_dll_directory(_d)
            except OSError:
                pass
_extra_paths = [BASE, os.path.join(BASE, 'lib')]
if os.path.isdir(SITE_PKGS):
    _extra_paths.append(SITE_PKGS)
if os.environ.get('EXD_TGWS_LIB'):
    _extra_paths.append(os.environ['EXD_TGWS_LIB'])
sys.path[:0] = _extra_paths


def watch(pid):
    if os.name == 'nt':
        import ctypes
        handle = ctypes.windll.kernel32.OpenProcess(0x00100000, False, pid)
        if handle:
            ctypes.windll.kernel32.WaitForSingleObject(handle, 0xFFFFFFFF)
        os._exit(0)
    import time
    while True:
        try:
            os.kill(pid, 0)
        except OSError:
            os._exit(0)
        time.sleep(2)


def run():
    pid = int(sys.argv[1])
    sys.argv = ['tg-ws-proxy'] + sys.argv[2:]
    threading.Thread(target=watch, args=(pid,), daemon=True).start()
    from proxy.tg_ws_proxy import main
    main()


run()
