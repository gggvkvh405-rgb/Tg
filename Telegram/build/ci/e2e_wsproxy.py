#!/usr/bin/env python3
"""CI end-to-end check for the bundled tg-ws-proxy.

Usage (bundled interpreter, proxy already running):
  python e2e_wsproxy.py --port 18443 --secret <32hex> --log <proxy stderr log> --tgws <python/tgws>

Checks:
  1. Standalone upstream reachability (informational): direct Telegram WS
     (DC IP + SNI kwsN.web.telegram.org) and Cloudflare-fronted WS, exactly
     the two routes RawWebSocket.connect() uses.
  2. A local client handshake that mirrors tdesktop's
     TcpConnection::prepareConnectionStartPrefix() byte-for-byte
     (plaintext nonce[0:56], AES-CTR encrypted tail at [56:64],
     VersionD 0xDDDDDDDD + dc id) against the running proxy.
  3. From the proxy log: the handshake was accepted AND an upstream route
     was actually established ("WS pool hit" or "fallback closed"),
     with no "bad handshake" / "no fallback available".

Exit code 0 = pass, 1 = fail.
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import os
import socket
import ssl
import struct
import sys
import time

TIMEOUT = 10.0
MARKER_TIMEOUT = 60.0


def ws_upgrade(host: str, server_hostname: str, path: str = "/apiws",
               *, sni: str | None = None) -> str:
    """TLS + WebSocket upgrade like RawWebSocket.connect(); returns status line."""
    ctx = ssl.create_default_context()
    if sni and sni != server_hostname:
        # Mirrors RawWebSocket's TLS-fronting context: keep CA validation, but
        # hostname validation is against the front/SNI host, not HTTP Host.
        ctx.check_hostname = False
    with socket.create_connection((host, 443), timeout=TIMEOUT) as sock:
        with ctx.wrap_socket(sock, server_hostname=sni or server_hostname) as ssock:
            key = base64.b64encode(os.urandom(16)).decode()
            req = (
                f"GET {path} HTTP/1.1\r\n"
                f"Host: {server_hostname}\r\n"
                f"Upgrade: websocket\r\n"
                f"Connection: Upgrade\r\n"
                f"Sec-WebSocket-Key: {key}\r\n"
                f"Sec-WebSocket-Version: 13\r\n"
                f"Sec-WebSocket-Protocol: binary\r\n"
                f"\r\n"
            )
            ssock.sendall(req.encode())
            data = b""
            while b"\r\n\r\n" not in data:
                chunk = ssock.recv(4096)
                if not chunk:
                    break
                data += chunk
            head = data.split(b"\r\n\r\n", 1)[0].decode("latin-1", "replace")
            return head.split("\r\n", 1)[0] if head else "empty response"


def check_upstreams(tgws_dir: str) -> None:
    """Informational reachability probes for both upstream route families."""
    sys.path.insert(0, tgws_dir)
    failures = []

    # Direct pool route: connect to the DC IP with SNI=domain (pool behavior).
    direct_ip, direct_domain = "149.154.167.220", "kws2.web.telegram.org"
    try:
        status = ws_upgrade(direct_ip, direct_domain)
        print(f"[upstream] direct  {direct_ip} SNI {direct_domain}: {status}")
        if "101" not in status:
            failures.append(f"direct WS status {status}")
    except Exception as exc:
        print(f"[upstream] direct  {direct_ip} SNI {direct_domain}: FAIL {exc!r}")
        failures.append(f"direct WS {exc!r}")

    # CF fronted route: DNS + TLS to kwsN.<cf-base> for a few built-in domains.
    from proxy.config import CFPROXY_DEFAULT_DOMAINS
    for base in CFPROXY_DEFAULT_DOMAINS[:3]:
        domain = f"kws2.{base}"
        try:
            status = ws_upgrade(domain, domain)
            print(f"[upstream] cf      {domain}: {status}")
            if "101" not in status:
                failures.append(f"cf WS {domain} status {status}")
        except Exception as exc:
            print(f"[upstream] cf      {domain}: FAIL {exc!r}")
            failures.append(f"cf WS {domain} {exc!r}")

    # Some deployments can reach this shared Telegram gateway even when a
    # DC-specific address is filtered. Probe it with DC1's own SNI/Host before
    # enabling shared-gateway fallback in the runtime pool. Informational only:
    # CI network policy can vary by region.
    shared_ip, dc1_domain = "149.154.167.220", "kws1.web.telegram.org"
    # This is the DC1 address returned by the CI resolver for the official
    # hostname; test it directly in case a local resolver pins another IP.
    dc1_alt_ip = "149.154.174.100"
    try:
        status = ws_upgrade(dc1_alt_ip, dc1_domain)
        print(f"[route-probe] DC1 alternate IP {dc1_alt_ip} "
              f"SNI {dc1_domain}: {status}")
    except Exception as exc:
        print(f"[route-probe] DC1 alternate IP {dc1_alt_ip} "
              f"SNI {dc1_domain}: FAIL {exc!r}")
    try:
        status = ws_upgrade(shared_ip, dc1_domain)
        print(f"[route-probe] DC1 via shared gateway {shared_ip} "
              f"SNI {dc1_domain}: {status}")
    except Exception as exc:
        print(f"[route-probe] DC1 via shared gateway {shared_ip} "
              f"SNI {dc1_domain}: FAIL {exc!r}")
    try:
        front_sni = "sprinthost.ru"
        status = ws_upgrade(shared_ip, dc1_domain, sni=front_sni)
        print(f"[route-probe] DC1 via shared gateway {shared_ip} "
              f"fronted SNI {front_sni}: {status}")
    except Exception as exc:
        print(f"[route-probe] DC1 via shared gateway {shared_ip} "
              f"fronted SNI {front_sni}: FAIL {exc!r}")
    for front_sni in ("kws2.web.telegram.org", "kws4.web.telegram.org"):
        try:
            status = ws_upgrade(shared_ip, dc1_domain, sni=front_sni)
            print(f"[route-probe] DC1 via shared gateway {shared_ip} "
                  f"SNI {front_sni}, Host {dc1_domain}: {status}")
        except Exception as exc:
            print(f"[route-probe] DC1 via shared gateway {shared_ip} "
                  f"SNI {front_sni}, Host {dc1_domain}: FAIL {exc!r}")

    # Resolve the official DC1 hostname normally as well as using the bundled
    # IP. A local DNS/CDN answer may provide a route that the static address
    # misses; log the resolver answer so field reports can compare it.
    try:
        answers = sorted({item[4][0] for item in socket.getaddrinfo(
            dc1_domain, 443, type=socket.SOCK_STREAM)})
        print(f"[route-probe] DC1 DNS {dc1_domain}: {', '.join(answers)}")
        status = ws_upgrade(dc1_domain, dc1_domain)
        print(f"[route-probe] DC1 via DNS {dc1_domain}: {status}")
    except Exception as exc:
        print(f"[route-probe] DC1 via DNS {dc1_domain}: FAIL {exc!r}")

    # Official Telegram Desktop built-in IPv6 endpoint for DC1. On networks
    # that filter the IPv4 DC route, native IPv6 may still be reachable.
    dc1_ipv6 = "2001:0b28:f23d:f001::a"
    try:
        status = ws_upgrade(dc1_ipv6, dc1_domain)
        print(f"[route-probe] DC1 IPv6 {dc1_ipv6} SNI {dc1_domain}: {status}")
    except Exception as exc:
        print(f"[route-probe] DC1 IPv6 {dc1_ipv6} SNI {dc1_domain}: FAIL {exc!r}")

    if len(failures) >= 4:
        # Everything unreachable from this network: upstream is universally
        # broken, not just one route — that is a hard failure.
        raise SystemExit(f"all upstream routes failed: {failures}")
    if failures:
        print(f"[upstream] partial failures (non-fatal, fallback may cover): {failures}")


def _good_nonce(nonce: bytes) -> bool:
    """Mirror TcpSocket::isGoodStartNonce()."""
    if nonce[0] in (0xEF, 0x00):
        return False
    first = struct.unpack_from("<I", nonce, 0)[0]
    second = struct.unpack_from("<I", nonce, 4)[0]
    if first in (0xEEEEEEEE, 0xDDDDDDDD, 0x02010316, 0x44414548):  # .. HEAD
        return False
    if second in (0x54534F50, 0x20544547, 0):  # POST, GET , zero
        return False
    return True


def build_start_prefix(secret16: bytes, dc_id: int = 2) -> bytes:
    """Mirror TcpConnection::prepareConnectionStartPrefix() for VersionD.

    wire[0:56]  = plaintext nonce (skip + prekey + iv)
    wire[56:64] = AES-CTR(nonce)[56:64] over the full nonce with
                  key = SHA256(nonce[8:40] + secret), iv = nonce[40:56],
                  where nonce[56:60] = 0xDDDDDDDD and nonce[60:62] = dc (LE).
    """
    from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

    while True:
        nonce = bytearray(os.urandom(64))
        if _good_nonce(bytes(nonce)):
            break
    struct.pack_into("<I", nonce, 56, 0xDDDDDDDD)
    struct.pack_into("<h", nonce, 60, dc_id)

    key = hashlib.sha256(bytes(nonce[8:40]) + secret16).digest()
    iv = bytes(nonce[40:56])
    encryptor = Cipher(algorithms.AES(key), modes.CTR(iv)).encryptor()
    stream = encryptor.update(bytes(nonce))
    return bytes(nonce[0:56]) + stream[56:64]


def read_log(path: str) -> str:
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            return fh.read()
    except OSError:
        return ""


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--secret", required=True, help="32 hex chars")
    parser.add_argument("--log", required=True, help="proxy stderr log file")
    parser.add_argument("--tgws", required=True, help="path to bundled tgws dir")
    parser.add_argument("--dc", type=int, default=2, help="MTProto DC id (default: 2)")
    parser.add_argument("--expect-ws-pool", action="store_true",
                        help="pass only when this DC gets a WS-pool hit")
    parser.add_argument("--skip-upstream", action="store_true")
    args = parser.parse_args()

    if not args.skip_upstream:
        check_upstreams(args.tgws)

    secret16 = bytes.fromhex(args.secret)
    wire = build_start_prefix(secret16, dc_id=args.dc)

    with socket.create_connection(("127.0.0.1", args.port), timeout=10) as sock:
        sock.settimeout(10)
        sock.sendall(wire)
        print(f"[handshake] sent {len(wire)}-byte VersionD start prefix to :{args.port}")

        # The proxy never writes before the relay starts, so detect an early
        # close (rejected handshake) while waiting for log markers.
        deadline = time.monotonic() + MARKER_TIMEOUT
        closed = False
        log_text = ""
        while time.monotonic() < deadline:
            time.sleep(1.0)
            log_text = read_log(args.log)
            if "bad handshake" in log_text:
                print("[handshake] REJECTED: proxy logged 'bad handshake'")
                return fail(log_text)
            pool_marker = f"DC{args.dc} -> WS pool hit"
            fallback_marker = f"DC{args.dc} fallback closed"
            if pool_marker in log_text or (
                    not args.expect_ws_pool and fallback_marker in log_text):
                print(f"[handshake] DC{args.dc} ACCEPTED and upstream established")
                print_marker_lines(log_text)
                return 0
            if f"DC{args.dc} no fallback available" in log_text:
                print(f"[handshake] DC{args.dc} handshake ok but NO upstream route available")
                return fail(log_text)
            if not closed:
                sock.setblocking(False)
                try:
                    data = sock.recv(1)
                    if data == b"":
                        closed = True
                        print("[handshake] proxy closed the connection")
                except (BlockingIOError, OSError):
                    pass
                finally:
                    sock.setblocking(True)
            if closed and time.monotonic() > deadline - MARKER_TIMEOUT + 15:
                # Closed early and no success marker appeared.
                return fail(log_text)

        print("[handshake] TIMEOUT waiting for upstream markers")
        return fail(log_text)


def print_marker_lines(log_text: str) -> None:
    for line in log_text.splitlines():
        if any(m in line for m in ("WS pool", "fallback", "handshake", "CF proxy", "stats:")):
            print(f"  | {line}")


def fail(log_text: str) -> int:
    print("=== proxy log (tail) ===")
    for line in log_text.splitlines()[-60:]:
        print(f"  | {line}")
    return 1


if __name__ == "__main__":
    sys.exit(main())
