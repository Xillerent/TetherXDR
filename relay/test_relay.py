import asyncio
import unittest

from relay import RelayServer


class RelayTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.relay = RelayServer("127.0.0.1", 0, wait_timeout=0.25,
                                 registration_timeout=0.25)
        await self.relay.start()
        self.port = self.relay.server.sockets[0].getsockname()[1]

    async def asyncTearDown(self):
        await self.relay.close()

    async def connect(self, role, room):
        reader, writer = await asyncio.open_connection("127.0.0.1", self.port)
        writer.write(f"TXR1 {role} {room}\n".encode("ascii"))
        await writer.drain()
        return reader, writer

    async def paired(self, room):
        host = await self.connect("HOST", room)
        ipad = await self.connect("IPAD", room)
        self.assertEqual(await asyncio.wait_for(host[0].readuntil(b"\n"), 1), b"OK\n")
        self.assertEqual(await asyncio.wait_for(ipad[0].readuntil(b"\n"), 1), b"OK\n")
        return host, ipad

    async def test_opaque_bidirectional_pair_and_eof(self):
        host, ipad = await self.paired("a" * 32)
        host[1].write(b"host-bytes\x00opaque")
        await host[1].drain()
        self.assertEqual(await asyncio.wait_for(ipad[0].readexactly(17), 1), b"host-bytes\x00opaque")
        ipad[1].write(b"ipad-reply")
        await ipad[1].drain()
        self.assertEqual(await asyncio.wait_for(host[0].readexactly(10), 1), b"ipad-reply")
        host[1].close()
        await asyncio.wait_for(ipad[0].read(), 1)
        ipad[1].close()

    async def test_disjoint_rooms_do_not_cross_pair(self):
        host_a = await self.connect("HOST", "b" * 32)
        ipad_b = await self.connect("IPAD", "c" * 32)
        await asyncio.sleep(0.04)
        self.assertFalse(host_a[0].at_eof())
        self.assertFalse(ipad_b[0].at_eof())
        ipad_a = await self.connect("IPAD", "b" * 32)
        host_b = await self.connect("HOST", "c" * 32)
        for reader, _ in (host_a, ipad_a, ipad_b, host_b):
            self.assertEqual(await asyncio.wait_for(reader.readuntil(b"\n"), 1), b"OK\n")
        for _, writer in (host_a, ipad_a, ipad_b, host_b):
            writer.close()

    async def test_wait_expiry_cleans_slot_and_allows_reregister(self):
        first = await self.connect("HOST", "d" * 32)
        self.assertEqual(await asyncio.wait_for(first[0].read(), 1), b"")
        first[1].close()
        host, ipad = await self.paired("d" * 32)
        host[1].close()
        ipad[1].close()

    async def test_waiter_disconnect_cleans_slot_promptly(self):
        abandoned = await self.connect("HOST", "9" * 32)
        abandoned[1].close()
        await asyncio.sleep(0.04)
        host, ipad = await self.paired("9" * 32)
        host[1].close()
        ipad[1].close()

    async def test_duplicate_same_role_rejected_incumbent_survives(self):
        incumbent = await self.connect("HOST", "e" * 32)
        duplicate = await self.connect("HOST", "e" * 32)
        self.assertEqual(await asyncio.wait_for(duplicate[0].read(), 1), b"")
        duplicate[1].close()
        ipad = await self.connect("IPAD", "e" * 32)
        self.assertEqual(await asyncio.wait_for(incumbent[0].readuntil(b"\n"), 1), b"OK\n")
        self.assertEqual(await asyncio.wait_for(ipad[0].readuntil(b"\n"), 1), b"OK\n")
        incumbent[1].close()
        ipad[1].close()

    async def test_eof_pair_can_reconnect_cleanly(self):
        first = await self.paired("f" * 32)
        first[0][1].close()
        await asyncio.wait_for(first[1][0].read(), 1)
        first[1][1].close()
        second = await self.paired("f" * 32)
        second[0][1].close()
        second[1][1].close()


    async def test_close_terminates_paired_waiting_and_partial_clients(self):
        host, ipad = await self.paired("a" * 32)
        waiting = await self.connect("HOST", "b" * 32)
        partial = await asyncio.open_connection("127.0.0.1", self.port)
        await asyncio.sleep(0)
        await asyncio.wait_for(self.relay.close(), 2)
        for reader, writer in (host, ipad, waiting, partial):
            self.assertEqual(await asyncio.wait_for(reader.read(), 1), b"")
            writer.close()
            await writer.wait_closed()
        self.assertEqual(self.relay.active_clients, 0)
        self.assertFalse(self.relay.waiting)
        self.assertFalse(self.relay.handlers)
        self.assertFalse(self.relay.writers)
        await self.relay.close()

if __name__ == "__main__":
    unittest.main()
