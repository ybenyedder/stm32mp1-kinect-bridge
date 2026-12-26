#!/usr/bin/env python3
"""TCP proxy for forwarding an STM32MP1 MJPEG camera stream to another interface.

Listens on PS3EYE_PROXY_HOST:PS3EYE_PROXY_PORT (default 0.0.0.0:8017) and
forwards TCP connections to PS3EYE_BACKEND_HOST:PS3EYE_BACKEND_PORT.
Pure Python stdlib with TCP keepalive so dropped mobile clients do not leak threads.
"""
from __future__ import annotations

import os
import socket
import socketserver
import sys
import threading

LISTEN_HOST = os.environ.get("PS3EYE_PROXY_HOST", "0.0.0.0")
LISTEN_PORT = int(os.environ.get("PS3EYE_PROXY_PORT", "8017"))
BACKEND_HOST = os.environ.get("PS3EYE_BACKEND_HOST", "stm32mp1.local")
BACKEND_PORT = int(os.environ.get("PS3EYE_BACKEND_PORT", "8017"))


def _tune_socket(sock: socket.socket) -> None:
    try:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
        if hasattr(socket, "TCP_KEEPIDLE"):
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_KEEPIDLE, 15)
        if hasattr(socket, "TCP_KEEPINTVL"):
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_KEEPINTVL, 5)
        if hasattr(socket, "TCP_KEEPCNT"):
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_KEEPCNT, 3)
    except OSError:
        pass


def _pipe(src: socket.socket, dst: socket.socket) -> None:
    try:
        while True:
            data = src.recv(65536)
            if not data:
                break
            dst.sendall(data)
    except OSError:
        pass
    finally:
        try:
            dst.shutdown(socket.SHUT_WR)
        except OSError:
            pass


class ProxyHandler(socketserver.BaseRequestHandler):
    def handle(self) -> None:
        client: socket.socket = self.request
        backend: socket.socket | None = None
        try:
            backend = socket.create_connection((BACKEND_HOST, BACKEND_PORT), timeout=3.0)
        except OSError as exc:
            body = f"502 Bad Gateway: backend camera unreachable ({exc})\n".encode()
            try:
                client.sendall(
                    b"HTTP/1.1 502 Bad Gateway\r\nContent-Type: text/plain\r\n"
                    + f"Content-Length: {len(body)}\r\nConnection: close\r\n\r\n".encode()
                    + body
                )
            except OSError:
                pass
            return
        try:
            backend.settimeout(None)
            client.settimeout(None)
            _tune_socket(backend)
            _tune_socket(client)
            t = threading.Thread(target=_pipe, args=(client, backend), daemon=True)
            t.start()
            _pipe(backend, client)
            t.join(timeout=2.0)
        finally:
            try:
                backend.close()
            except OSError:
                pass


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def main() -> int:
    srv = Server((LISTEN_HOST, LISTEN_PORT), ProxyHandler)
    print(
        f"[ps3eye-proxy] http://{LISTEN_HOST}:{LISTEN_PORT} -> http://{BACKEND_HOST}:{BACKEND_PORT}",
        flush=True,
    )
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
