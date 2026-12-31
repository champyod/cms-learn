#!/usr/bin/env python3
"""Minimal HTTP CONNECT forward proxy enforcing post-DNS public-IP filtering (ADR 0086).

Zero DB, S3, NATS, Valkey, or mTLS access. Connects directly to the validated resolved IP
address so DNS rebinding cannot bypass the private/loopback/link-local block.
"""

from __future__ import annotations

import ipaddress
import os
import select
import signal
import socket
import socketserver
import sys

LISTEN_HOST = os.environ.get("LLM_PROXY_LISTEN_HOST", "0.0.0.0")
LISTEN_PORT = int(os.environ.get("LLM_PROXY_LISTEN_PORT", "3128"))
ALLOWED_PORTS = {
    int(part.strip())
    for part in os.environ.get("LLM_ALLOWED_PORTS", "443").split(",")
    if part.strip()
}
ALLOWED_HOSTS = [
    part.strip().lower()
    for part in os.environ.get("LLM_ALLOWED_HOSTS", "").split(",")
    if part.strip()
]
CONNECT_TIMEOUT_SECONDS = 15.0
IDLE_TIMEOUT_SECONDS = 120.0
BUFFER_SIZE = 65536


def is_host_allowed(host: str) -> bool:
    if not ALLOWED_HOSTS:
        return True
    normalized = host.strip(".").lower()
    for pattern in ALLOWED_HOSTS:
        if pattern.startswith("."):
            if normalized.endswith(pattern) or normalized == pattern[1:]:
                return True
        elif normalized == pattern:
            return True
    return False


def resolve_public_target(host: str, port: int) -> tuple[int, str, int]:
    """Resolve host and reject if any returned IP is non-global."""
    try:
        infos = socket.getaddrinfo(host, port, type=socket.SOCK_STREAM)
    except socket.gaierror as exc:
        raise ValueError(f"dns lookup failed for {host}: {exc}") from exc
    if not infos:
        raise ValueError(f"no dns records for {host}")

    validated: list[tuple[int, str, int]] = []
    for family, _socktype, _proto, _canon, sockaddr in infos:
        raw_ip = sockaddr[0]
        addr = ipaddress.ip_address(raw_ip)
        if isinstance(addr, ipaddress.IPv6Address) and addr.ipv4_mapped is not None:
            addr = addr.ipv4_mapped
        if not addr.is_global:
            raise ValueError(f"blocked non-public destination ip {raw_ip} for {host}")
        validated.append((family, raw_ip, port))
    return validated[0]


def send_error(conn: socket.socket, status: str, message: str) -> None:
    body = (message + "\n").encode("utf-8", errors="replace")
    response = (
        f"HTTP/1.1 {status}\r\n"
        "Content-Type: text/plain; charset=utf-8\r\n"
        f"Content-Length: {len(body)}\r\n"
        "Connection: close\r\n\r\n"
    ).encode("ascii") + body
    try:
        conn.sendall(response)
    except OSError:
        pass


def relay(client: socket.socket, upstream: socket.socket) -> None:
    sockets = [client, upstream]
    while True:
        readable, _writable, errored = select.select(sockets, [], sockets, IDLE_TIMEOUT_SECONDS)
        if errored or not readable:
            return
        for src in readable:
            dst = upstream if src is client else client
            try:
                data = src.recv(BUFFER_SIZE)
            except OSError:
                return
            if not data:
                return
            try:
                dst.sendall(data)
            except OSError:
                return


class ProxyHandler(socketserver.BaseRequestHandler):
    def handle(self) -> None:
        conn = self.request
        conn.settimeout(CONNECT_TIMEOUT_SECONDS)
        header_buf = bytearray()
        while b"\r\n\r\n" not in header_buf:
            if len(header_buf) > 16384:
                send_error(conn, "431 Request Header Fields Too Large", "header too large")
                return
            chunk = conn.recv(4096)
            if not chunk:
                return
            header_buf.extend(chunk)

        first_line = header_buf.split(b"\r\n", 1)[0].decode("ascii", errors="replace")
        parts = first_line.split()
        if len(parts) < 3 or parts[0].upper() != "CONNECT":
            send_error(conn, "405 Method Not Allowed", "only CONNECT tunneling is supported")
            return

        target = parts[1]
        if target.startswith("["):
            host, sep, port_str = target[1:].partition("]:")
            if not sep:
                send_error(conn, "400 Bad Request", "malformed ipv6 authority")
                return
        else:
            host, sep, port_str = target.rpartition(":")
            if not sep or not host:
                send_error(conn, "400 Bad Request", "malformed authority")
                return

        try:
            port = int(port_str)
        except ValueError:
            send_error(conn, "400 Bad Request", "invalid port")
            return

        if port not in ALLOWED_PORTS:
            send_error(conn, "403 Forbidden", f"port {port} is not allowed")
            return
        if not is_host_allowed(host):
            send_error(conn, "403 Forbidden", f"host {host} is not allowlisted")
            return

        try:
            family, ip_str, resolved_port = resolve_public_target(host, port)
        except ValueError as exc:
            send_error(conn, "403 Forbidden", str(exc))
            return

        upstream = socket.socket(family, socket.SOCK_STREAM)
        upstream.settimeout(CONNECT_TIMEOUT_SECONDS)
        try:
            upstream.connect((ip_str, resolved_port))
        except OSError as exc:
            upstream.close()
            send_error(conn, "502 Bad Gateway", f"upstream connect failed: {exc}")
            return

        try:
            conn.sendall(b"HTTP/1.1 200 Connection Established\r\n\r\n")
            conn.settimeout(None)
            upstream.settimeout(None)
            relay(conn, upstream)
        finally:
            upstream.close()


class HealthAndProxyServer(socketserver.ThreadingMixIn, socketserver.TCPServer):
    allow_reuse_address = True
    daemon_threads = True


def main() -> int:
    with HealthAndProxyServer((LISTEN_HOST, LISTEN_PORT), ProxyHandler) as server:
        def _stop(_signum: int, _frame: object) -> None:
            server.shutdown()

        signal.signal(signal.SIGTERM, _stop)
        signal.signal(signal.SIGINT, _stop)
        sys.stderr.write(
            f"llm-egress-proxy: listening on {LISTEN_HOST}:{LISTEN_PORT} "
            f"(ports={sorted(ALLOWED_PORTS)}, hosts={ALLOWED_HOSTS or ['*']})\n"
        )
        sys.stderr.flush()
        server.serve_forever()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
