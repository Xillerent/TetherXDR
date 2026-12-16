"""Wire contract tests against a real local HTTP listener."""
import http.client
import threading
import unittest

from webrtc_signaling import BoundedHTTPServer, Handler, RendezvousStore


ROOM = "a" * 64
NONCE = "b" * 32
NEXT_NONCE = "c" * 32
MAC = b"d" * 64


class SignalingHTTPTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = BoundedHTTPServer(("127.0.0.1", 0), Handler,
                                       RendezvousStore(ttl=0.35, max_rooms=2))
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()
        cls.port = cls.server.server_address[1]

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.thread.join(timeout=2)

    def setUp(self):
        self.server.store = RendezvousStore(ttl=0.35, max_rooms=2)

    def request(self, method, path, body=None, headers=None):
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=2)
        conn.request(method, path, body=body, headers=headers or {})
        response = conn.getresponse()
        result = response.status, response.read()
        conn.close()
        return result

    def put_request(self, nonce=NONCE, room=ROOM):
        return self.request("PUT", f"/v1/rooms/{room}/request", nonce.encode("ascii"))

    def test_request_returns_exact_nonce_and_new_nonce_invalidates_slots(self):
        path = f"/v1/rooms/{ROOM}/request"
        self.assertEqual(self.request("GET", path)[0], 404)
        self.assertEqual(self.put_request(), (204, b""))
        self.assertEqual(self.put_request(), (204, b""))  # idempotent
        self.assertEqual(self.request("GET", path), (200, NONCE.encode()))
        offer_path = f"/v1/rooms/{ROOM}/{NONCE}/offer"
        payload = b"v1\n" + MAC + b"\na=offer\r\nm=video 9\r\n"
        self.assertEqual(self.request("PUT", offer_path, payload), (204, b""))
        self.assertEqual(self.request("GET", offer_path), (200, payload))
        self.assertEqual(self.request("PUT", offer_path, payload), (204, b""))
        self.assertEqual(self.request("PUT", offer_path, payload + b"x")[0], 409)
        self.assertEqual(self.put_request(NEXT_NONCE), (204, b""))
        self.assertEqual(self.request("GET", offer_path)[0], 404)

    def test_answer_contract_and_stale_or_unknown_nonce(self):
        path = f"/v1/rooms/{ROOM}/{NONCE}/answer"
        answer = b"v1\n" + MAC + b"\na=answer\n"
        self.assertEqual(self.request("PUT", path, answer)[0], 404)
        self.put_request()
        self.assertEqual(self.request("PUT", path, answer), (204, b""))
        self.assertEqual(self.request("GET", path), (200, answer))
        self.assertEqual(self.request("GET", f"/v1/rooms/{ROOM}/{NEXT_NONCE}/answer")[0], 404)

    def test_malformed_paths_and_envelopes_rejected(self):
        self.assertEqual(self.request("GET", f"/v1/rooms/{ROOM.upper()}/request")[0], 404)
        self.assertEqual(self.request("GET", f"/v1/rooms/{ROOM}/request/extra")[0], 404)
        path = f"/v1/rooms/{ROOM}/{NONCE}/offer"
        self.put_request()
        for body in (b"", b"v2\n" + MAC + b"\nsdp", b"v1\nshort\nsdp",
                     b"v1\n" + b"G" * 64 + b"\nsdp", b"v1\n" + MAC + b"sdp"):
            self.assertEqual(self.request("PUT", path, body)[0], 400, body)
        self.assertEqual(self.request("PUT", f"/v1/rooms/{ROOM}/request", b"e" * 32 + b"\n")[0], 400)
        self.assertEqual(self.request("POST", path, b"")[0], 405)

    def test_body_limit_and_expiration(self):
        request_path = f"/v1/rooms/{ROOM}/request"
        self.assertEqual(self.request("PUT", request_path, None,
                                      {"Content-Length": str(1024 * 1024 + 1)})[0], 413)
        self.assertEqual(self.put_request(), (204, b""))
        import time
        time.sleep(0.4)
        self.assertEqual(self.request("GET", request_path)[0], 404)


    def test_reads_and_repeated_writes_do_not_extend_lease(self):
        from unittest.mock import patch
        from webrtc_signaling import RendezvousStore
        store = RendezvousStore(ttl=10)
        with patch("webrtc_signaling.time.monotonic", return_value=100):
            self.assertTrue(store.put_request(ROOM, NONCE))
        with patch("webrtc_signaling.time.monotonic", return_value=109):
            self.assertEqual(store.get_request(ROOM), NONCE.encode("ascii"))
            self.assertTrue(store.put_request(ROOM, NONCE))
            self.assertEqual(store.put_value(ROOM, NONCE, "offer", b"data"), 204)
            self.assertEqual(store.get_value(ROOM, NONCE, "offer"), b"data")
        with patch("webrtc_signaling.time.monotonic", return_value=110):
            self.assertIsNone(store.get_request(ROOM))
            self.assertIsNone(store.get_value(ROOM, NONCE, "offer"))
            self.assertEqual(store.put_value(ROOM, NONCE, "offer", b"data"), 404)

    def test_slow_headers_have_absolute_connection_deadline(self):
        import socket
        from unittest.mock import patch
        with patch("webrtc_signaling.REQUEST_TIMEOUT", 0.2):
            with socket.create_connection(("127.0.0.1", self.port), timeout=2) as sock:
                sock.sendall(b"GET / HTTP/1.1\r\nHost: localhost\r\n")
                try:
                    self.assertEqual(sock.recv(1), b"")
                except ConnectionResetError:
                    pass
            # A fresh request still succeeds after the expired connection.
            self.assertEqual(self.put_request(), (204, b""))

if __name__ == "__main__":
    unittest.main()
