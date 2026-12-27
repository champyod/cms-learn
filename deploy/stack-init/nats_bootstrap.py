#!/usr/bin/env python3
"""Idempotent NATS JetStream stream and DLQ advisory bootstrap over mTLS (ADR 0088).

Uses Python stdlib ssl/socket only so stack-init carries zero extra third-party binaries.
"""

from __future__ import annotations

import argparse
import json
import os
import socket
import ssl
import sys
import uuid
from pathlib import Path
from urllib.parse import urlparse


def read_crlf_line(sock: socket.socket | ssl.SSLSocket, buf: bytearray) -> bytes:
    while b"\r\n" not in buf:
        chunk = sock.recv(4096)
        if not chunk:
            raise RuntimeError("unexpected EOF from NATS server")
        buf.extend(chunk)
    idx = buf.index(b"\r\n")
    line = bytes(buf[:idx])
    del buf[: idx + 2]
    return line


def read_exact(sock: ssl.SSLSocket, buf: bytearray, count: int) -> bytes:
    while len(buf) < count:
        chunk = sock.recv(max(4096, count - len(buf)))
        if not chunk:
            raise RuntimeError("unexpected EOF reading NATS payload")
        buf.extend(chunk)
    data = bytes(buf[:count])
    del buf[:count]
    return data


class NatsTlsClient:
    def __init__(self, url: str, cert_file: str, key_file: str, ca_file: str) -> None:
        parsed = urlparse(url)
        if parsed.scheme != "tls":
            raise ValueError(f"expected tls:// NATS url, got {url}")
        self.host = parsed.hostname or "nats"
        self.port = parsed.port or 4222
        self.user = parsed.username
        self.password = parsed.password
        ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH, cafile=ca_file)
        ctx.minimum_version = ssl.TLSVersion.TLSv1_3
        ctx.load_cert_chain(certfile=cert_file, keyfile=key_file)
        self.buf = bytearray()
        # nats.conf has no handshake_first: the server sends plaintext INFO before the TLS handshake.
        raw = socket.create_connection((self.host, self.port), timeout=15.0)
        raw.settimeout(15.0)
        info_line = read_crlf_line(raw, self.buf)
        if not info_line.startswith(b"INFO "):
            raw.close()
            raise RuntimeError(f"expected NATS INFO, got {info_line!r}")
        self.sock = ctx.wrap_socket(raw, server_hostname=self.host)
        connect_opts: dict[str, object] = {
            "verbose": False,
            "pedantic": False,
            "tls_required": True,
            "name": "cms-stack-init",
            "lang": "python",
            "protocol": 1,
        }
        if self.user:
            connect_opts["user"] = self.user
        if self.password:
            connect_opts["pass"] = self.password
        self.sock.sendall(f"CONNECT {json.dumps(connect_opts)}\r\nPING\r\n".encode("utf-8"))
        while True:
            reply = read_crlf_line(self.sock, self.buf)
            if reply == b"PONG":
                break
            if reply.startswith(b"-ERR"):
                raise RuntimeError(f"NATS connect error: {reply.decode('utf-8', errors='replace')}")

    def request_json(self, subject: str, payload: dict[str, object]) -> dict[str, object]:
        inbox = f"_INBOX.{uuid.uuid4().hex}"
        sub_id = uuid.uuid4().hex[:8]
        body = json.dumps(payload).encode("utf-8")
        cmd = (
            f"SUB {inbox} {sub_id}\r\n"
            f"UNSUB {sub_id} 1\r\n"
            f"PUB {subject} {inbox} {len(body)}\r\n"
        ).encode("ascii") + body + b"\r\n"
        self.sock.sendall(cmd)
        while True:
            line = read_crlf_line(self.sock, self.buf)
            if line == b"PING":
                self.sock.sendall(b"PONG\r\n")
                continue
            if line.startswith(b"-ERR"):
                raise RuntimeError(f"NATS error on {subject}: {line.decode('utf-8', errors='replace')}")
            if line.startswith(b"MSG "):
                parts = line.split()
                nbytes = int(parts[-1])
                data = read_exact(self.sock, self.buf, nbytes)
                _crlf = read_exact(self.sock, self.buf, 2)
                return json.loads(data.decode("utf-8"))

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass


def stream_config_payload(stream: dict[str, object]) -> dict[str, object]:
    payload: dict[str, object] = {
        "name": stream["name"],
        "subjects": stream["subjects"],
        "retention": stream.get("retention", "limits"),
        "storage": stream.get("storage", "file"),
        "num_replicas": stream.get("num_replicas", 1),
        "max_msgs": stream.get("max_msgs", -1),
        "max_bytes": stream.get("max_bytes", -1),
        "max_age": stream.get("max_age_ns", 0),
        "duplicate_window": stream.get("duplicate_window_ns", 0),
        "discard": stream.get("discard", "old"),
        "allow_rollup_hdrs": stream.get("allow_rollup_hdrs", False),
        "allow_direct": stream.get("allow_direct", False),
    }
    return payload


def ensure_stream(client: NatsTlsClient, stream: dict[str, object]) -> None:
    name = str(stream["name"])
    cfg = stream_config_payload(stream)
    info = client.request_json(f"$JS.API.STREAM.INFO.{name}", {})
    if "error" in info:
        err = info["error"]
        if not (isinstance(err, dict) and err.get("err_code") == 10059):
            raise RuntimeError(f"stream info {name} failed: {err}")
        res = client.request_json(f"$JS.API.STREAM.CREATE.{name}", cfg)
        if "error" in res:
            raise RuntimeError(f"stream create {name} failed: {res['error']}")
        print(f"nats stream {name}: created")
        return
    upd = client.request_json(f"$JS.API.STREAM.UPDATE.{name}", cfg)
    if "error" in upd:
        raise RuntimeError(f"stream update {name} failed: {upd['error']}")
    print(f"nats stream {name}: updated")


def ensure_dlq_advisory_consumer(client: NatsTlsClient) -> None:
    # Bind a durable pull consumer on CMS_DLQ so exhausted-delivery records are retained cleanly.
    cfg = {
        "stream_name": "CMS_DLQ",
        "config": {
            "durable_name": "dlq-observer",
            "ack_policy": "explicit",
            "filter_subject": "cms.dlq.>",
            "max_deliver": 5,
            "ack_wait": 30_000_000_000,
        },
    }
    res = client.request_json("$JS.API.CONSUMER.CREATE.CMS_DLQ.dlq-observer", cfg)
    if "error" in res:
        err = res["error"]
        if not (isinstance(err, dict) and err.get("err_code") == 10014):
            raise RuntimeError(f"dlq consumer bind failed: {err}")
    print("nats consumer CMS_DLQ/dlq-observer: ensured")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--streams", required=True)
    args = parser.parse_args()

    url = os.environ.get("CMS_NATS_URL", "tls://nats:4222")
    cert_file = os.environ.get("CMS_MTLS_CERT_FILE", "/var/lib/cms-learn/tls/current/tls.crt")
    key_file = os.environ.get("CMS_MTLS_KEY_FILE", "/var/lib/cms-learn/tls/current/tls.key")
    ca_file = os.environ.get("CMS_MTLS_CA_FILE", "/var/lib/cms-learn/tls/current/ca.crt")
    if os.environ.get("CMS_NATS_CREDENTIALS_FILE"):
        creds = Path(os.environ["CMS_NATS_CREDENTIALS_FILE"]).read_text(encoding="utf-8").strip()
        if creds and "@" not in url:
            parsed = urlparse(url)
            url = f"{parsed.scheme}://{creds}@{parsed.hostname}:{parsed.port or 4222}"

    doc = json.loads(Path(args.streams).read_text(encoding="utf-8"))
    streams = doc.get("streams")
    if not isinstance(streams, list) or not streams:
        raise RuntimeError(f"{args.streams} contains no streams")

    client = NatsTlsClient(url, cert_file, key_file, ca_file)
    try:
        for stream in streams:
            ensure_stream(client, stream)
        ensure_dlq_advisory_consumer(client)
    finally:
        client.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
