#!/usr/bin/env python3
"""Small, bounded HTTP rendezvous store for TetherXDR WebRTC SDP."""
from __future__ import annotations

import argparse
import re
import threading
import time
from dataclasses import dataclass, field
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit

ROOM_RE = re.compile(r"[0-9a-f]{64}\Z")
NONCE_RE = re.compile(r"[0-9a-f]{32}\Z")
MAC_RE = re.compile(rb"[0-9a-f]{64}\Z")
MAX_BODY = 1024 * 1024
MAX_ROOMS = 1024
TTL_SECONDS = 300.0
MAX_THREADS = 32
REQUEST_TIMEOUT = 10.0


@dataclass
class Room:
    nonce: str
    touched: float
    values: dict[str, bytes] = field(default_factory=dict)


class RendezvousStore:
    def __init__(self, ttl: float = TTL_SECONDS, max_rooms: int = MAX_ROOMS):
        self.ttl = ttl
        self.max_rooms = max_rooms
        self.rooms: dict[str, Room] = {}
        self.lock = threading.RLock()

    def _expire(self, now: float) -> None:
        for room_id in [k for k, v in self.rooms.items() if now - v.touched >= self.ttl]:
            del self.rooms[room_id]

    def get_request(self, room_id: str) -> bytes | None:
        now = time.monotonic()
        with self.lock:
            self._expire(now)
            item = self.rooms.get(room_id)
            if item is None:
                return None
            return item.nonce.encode("ascii")

    def put_request(self, room_id: str, nonce: str) -> bool:
        now = time.monotonic()
        with self.lock:
            self._expire(now)
            item = self.rooms.get(room_id)
            if item is None:
                if len(self.rooms) >= self.max_rooms:
                    return False
                self.rooms[room_id] = Room(nonce, now)
            elif item.nonce != nonce:
                item.nonce = nonce
                item.values.clear()
                item.touched = now
            return True

    def get_value(self, room_id: str, nonce: str, role: str) -> bytes | None:
        now = time.monotonic()
        with self.lock:
            self._expire(now)
            item = self.rooms.get(room_id)
            if item is None or item.nonce != nonce:
                return None
            return item.values.get(role)

    def put_value(self, room_id: str, nonce: str, role: str, body: bytes) -> int:
        now = time.monotonic()
        with self.lock:
            self._expire(now)
            item = self.rooms.get(room_id)
            if item is None or item.nonce != nonce:
                return 404
            previous = item.values.get(role)
            if previous is not None and previous != body:
                return 409
            item.values[role] = body
            return 204


class BoundedHTTPServer(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 64

    def __init__(self, address, handler, store: RendezvousStore, max_threads: int = MAX_THREADS):
        super().__init__(address, handler)
        self.store = store
        self.slots = threading.BoundedSemaphore(max_threads)

    def get_request(self):
        request, address = super().get_request()
        request.settimeout(REQUEST_TIMEOUT)
        return request, address

    def process_request(self, request, client_address):
        if not self.slots.acquire(blocking=False):
            self.shutdown_request(request)
            return
        try:
            super().process_request(request, client_address)
        except BaseException:
            self.slots.release()
            raise

    def handle_error(self, request, client_address):
        # Disconnected or expired clients are expected during normal operation.
        import sys
        if isinstance(sys.exc_info()[1], (ConnectionError, TimeoutError)):
            return
        super().handle_error(request, client_address)

    def process_request_thread(self, request, client_address):
        # A socket timeout alone can be extended indefinitely by slow reads.
        # Bound the entire connection, including request headers and body.
        import socket

        def expire():
            try:
                request.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

        timer = threading.Timer(REQUEST_TIMEOUT, expire)
        timer.daemon = True
        timer.start()
        try:
            super().process_request_thread(request, client_address)
        finally:
            timer.cancel()
            self.slots.release()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "TetherXDRSignaling/1"
    sys_version = ""

    def log_message(self, fmt, *args):
        # Request paths/bodies can carry rendezvous metadata; never log requests.
        pass

    @property
    def store(self) -> RendezvousStore:
        return self.server.store  # type: ignore[attr-defined]

    def _send(self, status: int, body: bytes = b"") -> None:
        self.send_response(status)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Connection", "close")
        self.end_headers()
        if body:
            self.wfile.write(body)
        self.close_connection = True

    def _path(self):
        # Ignore proxy headers entirely; route only on the origin-form request target.
        path = urlsplit(self.path).path
        m = re.fullmatch(r"/v1/rooms/([0-9a-f]{64})/request", path)
        if m:
            return ("request", m.group(1))
        m = re.fullmatch(r"/v1/rooms/([0-9a-f]{64})/([0-9a-f]{32})/(offer|answer)", path)
        if m:
            return ("value", m.group(1), m.group(2), m.group(3))
        return None

    def _read_body(self, *, validate_envelope: bool = True):
        if self.headers.get("Transfer-Encoding"):
            self._send(400)
            return None
        raw_length = self.headers.get("Content-Length")
        if raw_length is None or not raw_length.isascii() or not raw_length.isdecimal():
            self._send(400)
            return None
        length = int(raw_length)
        if length > MAX_BODY:
            self._send(413)
            return None
        body = self.rfile.read(length)
        if len(body) != length:
            self._send(400)
            return None
        if not validate_envelope:
            return body
        # Envelope is two LF delimiters; SDP bytes after the second LF are opaque.
        first = body.find(b"\n")
        second = body.find(b"\n", first + 1) if first >= 0 else -1
        if first != 2 or body[:first] != b"v1" or second != first + 1 + 64:
            self._send(400)
            return None
        if not MAC_RE.fullmatch(body[first + 1:second]):
            self._send(400)
            return None
        return body

    def do_GET(self):
        route = self._path()
        if route is None:
            self._send(404); return
        if route[0] == "request":
            value = self.store.get_request(route[1])
        else:
            value = self.store.get_value(route[1], route[2], route[3])
        self._send(200, value) if value is not None else self._send(404)

    def do_PUT(self):
        route = self._path()
        if route is None:
            self._send(404); return
        if route[0] == "request":
            body = self._read_body(validate_envelope=False)
            if body is None:
                return
            try:
                nonce = body.decode("ascii")
            except UnicodeDecodeError:
                self._send(400); return
            if not NONCE_RE.fullmatch(nonce):
                self._send(400); return
            if not self.store.put_request(route[1], nonce):
                self._send(503); return
            self._send(204)
            return
        body = self._read_body()
        if body is None:
            return
        self._send(self.store.put_value(route[1], route[2], route[3], body))

    def do_POST(self): self._send(405)
    def do_DELETE(self): self._send(405)


def serve(bind: str = "127.0.0.1", port: int = 8765) -> None:
    server = BoundedHTTPServer((bind, port), Handler, RendezvousStore())
    print(f"WebRTC signaling listening on {bind}:{server.server_address[1]}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8765)
    args = parser.parse_args()
    serve(args.bind, args.port)


if __name__ == "__main__":
    main()
