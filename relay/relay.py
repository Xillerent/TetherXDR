#!/usr/bin/env python3
"""Minimal opaque TCP rendezvous relay for TetherXDR."""
from __future__ import annotations

import argparse
import asyncio
import re
import signal
from dataclasses import dataclass
from typing import Optional

ROOM_RE = re.compile(rb"[0-9a-f]{32}\Z")
MAX_CLIENTS = 256
MAX_WAITING_ROOMS = 128
REGISTRATION_TIMEOUT = 5.0
WAIT_TIMEOUT = 25.0
STREAM_LIMIT = 256
PIPE_CHUNK = 64 * 1024


@dataclass
class Waiter:
    future: asyncio.Future
    writer: asyncio.StreamWriter


class RelaySession:
    def __init__(self, first: asyncio.StreamWriter, second: asyncio.StreamWriter):
        self.writers = (first, second)
        self.readers: dict[asyncio.StreamWriter, asyncio.StreamReader] = {}
        self.done = asyncio.Event()
        self.task: asyncio.Task | None = None

    async def attach(self, writer: asyncio.StreamWriter, reader: asyncio.StreamReader) -> None:
        self.readers[writer] = reader
        if len(self.readers) == 2:
            self.task = asyncio.create_task(self._run())
        await self.done.wait()

    def abort(self) -> None:
        if self.task is not None and not self.task.done() and not self.task.cancelling():
            self.task.cancel()
        for endpoint in self.writers:
            endpoint.close()
        self.done.set()

    async def _run(self) -> None:
        tasks = [asyncio.create_task(RelayServer._copy(self.readers[src], dst))
                 for src, dst in ((self.writers[0], self.writers[1]),
                                  (self.writers[1], self.writers[0]))]
        try:
            finished, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
            for task in finished:
                task.result()
        except (ConnectionError, OSError):
            pass
        finally:
            for task in tasks:
                task.cancel()
            await asyncio.gather(*tasks, return_exceptions=True)
            for endpoint in self.writers:
                endpoint.close()
            self.done.set()


class RelayServer:
    def __init__(self, bind: str = "127.0.0.1", port: int = 27422,
                 *, max_clients: int = MAX_CLIENTS,
                 max_waiting_rooms: int = MAX_WAITING_ROOMS,
                 registration_timeout: float = REGISTRATION_TIMEOUT,
                 wait_timeout: float = WAIT_TIMEOUT):
        self.bind = bind
        self.port = port
        self.max_clients = max_clients
        self.max_waiting_rooms = max_waiting_rooms
        self.registration_timeout = registration_timeout
        self.wait_timeout = wait_timeout
        self.waiting: dict[tuple[bytes, bytes], Waiter] = {}
        self.active_clients = 0
        self.handlers: set[asyncio.Task] = set()
        self.writers: set[asyncio.StreamWriter] = set()
        self.closing = False
        self.server: Optional[asyncio.AbstractServer] = None

    async def start(self) -> None:
        self.closing = False
        self.server = await asyncio.start_server(
            self._handle, self.bind, self.port, limit=STREAM_LIMIT, backlog=64
        )

    async def close(self) -> None:
        self.closing = True
        server, self.server = self.server, None
        if server:
            server.close()
        for waiter in list(self.waiting.values()):
            waiter.future.cancel()
            waiter.writer.close()
        self.waiting.clear()
        for writer in list(self.writers):
            writer.close()
        tasks = list(self.handlers)
        for task in tasks:
            task.cancel()
        if tasks:
            await asyncio.gather(*tasks, return_exceptions=True)
        if server:
            await server.wait_closed()

    async def _handle(self, reader: asyncio.StreamReader,
                      writer: asyncio.StreamWriter) -> None:
        if self.closing or self.active_clients >= self.max_clients:
            writer.close()
            try:
                await writer.wait_closed()
            except (ConnectionError, OSError):
                pass
            return
        task = asyncio.current_task()
        self.handlers.add(task)
        self.writers.add(writer)
        self.active_clients += 1
        try:
            await self._serve_client(reader, writer)
        except (ConnectionError, OSError,
                asyncio.IncompleteReadError, asyncio.LimitOverrunError,
                asyncio.TimeoutError, ValueError):
            pass
        finally:
            writer.close()
            try:
                await writer.wait_closed()
            except (ConnectionError, OSError):
                pass
            finally:
                self.active_clients -= 1
                self.handlers.discard(task)
                self.writers.discard(writer)

    async def _serve_client(self, reader: asyncio.StreamReader,
                            writer: asyncio.StreamWriter) -> None:
        line = await asyncio.wait_for(reader.readuntil(b"\n"),
                                      self.registration_timeout)
        # Only exact ASCII registrations with LF are accepted; CRLF is invalid.
        if not line.endswith(b"\n") or b"\r" in line:
            return
        parts = line[:-1].split(b" ")
        if (len(parts) != 3 or parts[0] != b"TXR1" or
                parts[1] not in (b"HOST", b"IPAD") or
                not ROOM_RE.fullmatch(parts[2])):
            return
        role, room = parts[1], parts[2]
        key = (room, role)
        opposite = (room, b"IPAD" if role == b"HOST" else b"HOST")

        # A duplicate same-role registration is rejected without disrupting
        # the incumbent waiter.  Remove only after the incumbent is gone.
        if key in self.waiting:
            return
        peer = self.waiting.pop(opposite, None)
        if peer is not None:
            session = RelaySession(peer.writer, writer)
            if not peer.future.done():
                peer.future.set_result(session)
        else:
            if (len({r for r, _ in self.waiting}) >= self.max_waiting_rooms and
                    not any(r == room for r, _ in self.waiting)):
                return
            future = asyncio.get_running_loop().create_future()
            waiter = Waiter(future=future, writer=writer)
            self.waiting[key] = waiter
            disconnect = asyncio.create_task(reader.read(1))
            try:
                finished, _ = await asyncio.wait(
                    (future, disconnect), timeout=self.wait_timeout,
                    return_when=asyncio.FIRST_COMPLETED)
                if future not in finished:
                    # Client EOF or wait expiry removes the rendezvous slot
                    # promptly. Bytes before pairing are not a valid protocol.
                    return
                session = future.result()
            finally:
                disconnect.cancel()
                await asyncio.gather(disconnect, return_exceptions=True)
                if self.waiting.get(key) is waiter:
                    del self.waiting[key]
                if not future.done():
                    future.cancel()

        # Both endpoints learn only that the opaque byte tunnel is open.
        try:
            writer.write(b"OK\n")
            await writer.drain()
            await session.attach(writer, reader)
        except BaseException:
            session.abort()
            if session.task is not None:
                await asyncio.gather(session.task, return_exceptions=True)
            raise

    @staticmethod
    async def _copy(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        while True:
            data = await reader.read(PIPE_CHUNK)
            if not data:
                return
            writer.write(data)
            await writer.drain()


async def run_server(bind: str, port: int) -> None:
    relay = RelayServer(bind, port)
    await relay.start()
    assert relay.server is not None
    sockets = relay.server.sockets or []
    for sock in sockets:
        print(f"TetherXDR relay listening on {sock.getsockname()[0]}:{sock.getsockname()[1]}", flush=True)
    stop = asyncio.Event()
    loop = asyncio.get_running_loop()
    for sig in (signal.SIGINT, signal.SIGTERM):
        try:
            loop.add_signal_handler(sig, stop.set)
        except (NotImplementedError, RuntimeError):
            pass
    try:
        await stop.wait()
    finally:
        await relay.close()


def main() -> None:
    parser = argparse.ArgumentParser(description="Opaque TetherXDR TCP rendezvous relay")
    parser.add_argument("--bind", default="127.0.0.1", help="interface address (default: loopback)")
    parser.add_argument("--port", type=int, default=27422, help="TCP port (default: 27422)")
    args = parser.parse_args()
    try:
        asyncio.run(run_server(args.bind, args.port))
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
