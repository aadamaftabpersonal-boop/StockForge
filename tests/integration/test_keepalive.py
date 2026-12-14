"""Persistent (keep-alive) connections: opt-in, bounded, and never at the cost of a worker thread.

The contract under test:
  * a client that does not ask for keep-alive gets exactly the old behaviour (Connection: close);
  * `Connection: keep-alive` gets several requests on one socket;
  * an idle persistent connection holds NO worker (one worker, many idle sockets, a new client is served);
  * idle, per-connection request and pipelining limits close the connection cleanly;
  * a slow request on a kept connection still hits the read deadline (slowloris);
  * shutdown with idle connections open is prompt and clean."""
import socket
import time
import unittest

import dbtools
from harness import Server, metrics, request

KA = b"GET /healthz HTTP/1.1\r\nHost: t\r\nConnection: keep-alive\r\n\r\n"


def read_one(sock, timeout=5):
    """Reads exactly one response (Content-Length framed). Returns (status, headers, body) or None on EOF."""
    sock.settimeout(timeout)
    data = b""
    while b"\r\n\r\n" not in data:
        chunk = sock.recv(65536)
        if not chunk:
            return None
        data += chunk
    head, _, rest = data.partition(b"\r\n\r\n")
    lines = head.decode("latin1").split("\r\n")
    headers = {k.strip().lower(): v.strip() for k, _, v in (ln.partition(":") for ln in lines[1:])}
    n = int(headers.get("content-length", "0"))
    while len(rest) < n:
        chunk = sock.recv(65536)
        if not chunk:
            return None
        rest += chunk
    return int(lines[0].split()[1]), headers, rest[:n]


def at_eof(sock, within=3.0):
    """True if the server closes the connection within `within` seconds."""
    sock.settimeout(within)
    try:
        return sock.recv(1) == b""
    except socket.timeout:
        return False
    except ConnectionError:
        return True


class KeepAlive(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        dbtools.ensure_ready()
        cls.srv = Server(SF_WORKERS=2, SF_KEEPALIVE_IDLE_MS=1500, SF_KEEPALIVE_MAX_REQUESTS=5)

    @classmethod
    def tearDownClass(cls):
        cls.srv.stop()

    def test_default_is_still_connection_close(self):
        s = self.srv.connect()
        s.sendall(b"GET /healthz HTTP/1.1\r\nHost: t\r\n\r\n")
        st, h, _ = read_one(s)
        self.assertEqual((st, h["connection"]), (200, "close"))
        self.assertTrue(at_eof(s))
        s.close()

    def test_explicit_close_wins(self):
        s = self.srv.connect()
        s.sendall(b"GET /healthz HTTP/1.1\r\nHost: t\r\nConnection: keep-alive, close\r\n\r\n")
        st, h, _ = read_one(s)
        self.assertEqual(h["connection"], "close")
        self.assertTrue(at_eof(s))
        s.close()

    def test_several_requests_on_one_connection(self):
        before = metrics(self.srv)["keepalive_reused_requests"]
        s = self.srv.connect()
        for i in range(3):
            s.sendall(KA)
            st, h, body = read_one(s)
            self.assertEqual((st, h["connection"]), (200, "keep-alive"), i)
            self.assertIn("timeout=", h["keep-alive"])
            self.assertIn(b"ok", body)
        s.close()
        self.assertEqual(metrics(self.srv)["keepalive_reused_requests"] - before, 2)   # 1st request is not a reuse

    def test_404_keeps_the_connection_but_bad_request_closes_it(self):
        s = self.srv.connect()
        s.sendall(b"GET /api/v1/nope HTTP/1.1\r\nHost: t\r\nConnection: keep-alive\r\n\r\n")
        st, h, _ = read_one(s)
        self.assertEqual((st, h["connection"]), (404, "keep-alive"))
        s.sendall(KA)
        self.assertEqual(read_one(s)[0], 200)                                           # still usable
        s.sendall(b"GET /healthz HTTP/1.1\r\nHost: t\r\nConnection: keep-alive\r\nContent-Length: x\r\n\r\n")
        st, h, _ = read_one(s)
        self.assertEqual((st, h["connection"]), (400, "close"))
        self.assertTrue(at_eof(s))
        s.close()

    def test_connection_closes_after_the_request_cap(self):
        s = self.srv.connect()
        seen = []
        for _ in range(5):
            s.sendall(KA)
            seen.append(read_one(s)[1]["connection"])
        self.assertEqual(seen, ["keep-alive"] * 4 + ["close"])                          # SF_KEEPALIVE_MAX_REQUESTS=5
        self.assertTrue(at_eof(s))
        s.close()

    def test_idle_connection_is_closed_after_the_idle_timeout(self):
        s = self.srv.connect()
        s.sendall(KA)
        self.assertEqual(read_one(s)[0], 200)
        t0 = time.time()
        self.assertTrue(at_eof(s, within=4))
        self.assertGreater(time.time() - t0, 1.0)                                       # not before the 1.5 s idle limit
        s.close()

    def test_pipelined_requests_are_answered_once_then_closed(self):
        s = self.srv.connect()
        s.sendall(KA + KA)                                                              # both in one segment
        st, h, _ = read_one(s)
        self.assertEqual((st, h["connection"]), (200, "close"))                         # extra bytes: must not be kept
        self.assertTrue(at_eof(s))
        s.close()

    def test_http_1_0_without_header_closes(self):
        st, h, _ = request(self.srv, b"GET /healthz HTTP/1.0\r\nHost: t\r\n\r\n")
        self.assertEqual((st, h["connection"]), (200, "close"))

    def test_slow_request_on_a_kept_connection_still_times_out(self):
        srv = Server(SF_WORKERS=1, SF_READ_TIMEOUT_MS=400, SF_KEEPALIVE_IDLE_MS=5000)
        try:
            s = srv.connect()
            s.sendall(KA)
            self.assertEqual(read_one(s)[0], 200)
            s.sendall(b"GET /healthz HTTP/1.1\r\nHo")                                   # then stall mid-headers
            st, h, _ = read_one(s, timeout=5)
            self.assertEqual(st, 408)
            s.close()
        finally:
            srv.stop()


class IdleConnectionsHoldNoWorker(unittest.TestCase):
    def test_one_worker_many_idle_connections_new_client_still_served(self):
        srv = Server(SF_WORKERS=1, SF_QUEUE_CAP=4, SF_KEEPALIVE_IDLE_MS=10000)
        try:
            idle = []
            for _ in range(30):                                                         # far more than workers + queue
                s = srv.connect()
                s.sendall(KA)
                self.assertEqual(read_one(s)[0], 200)
                idle.append(s)
            t0 = time.time()
            st, _, _ = request(srv, b"GET /healthz HTTP/1.1\r\nHost: t\r\n\r\n")        # a new client, plain close
            self.assertEqual(st, 200)
            self.assertLess(time.time() - t0, 1.0)
            for s in idle[::7]:                                                         # and the idle ones still work
                s.sendall(KA)
                self.assertEqual(read_one(s)[0], 200)
            for s in idle:
                s.close()
        finally:
            srv.stop()

    def test_idle_cap_stops_promising_keep_alive(self):
        srv = Server(SF_WORKERS=2, SF_KEEPALIVE_MAX_IDLE=3, SF_KEEPALIVE_IDLE_MS=10000)
        try:
            socks, answers = [], []
            for _ in range(6):
                s = srv.connect()
                s.sendall(KA)
                answers.append(read_one(s)[1]["connection"])
                socks.append(s)
                time.sleep(0.1)                                                         # let the worker finish parking
            self.assertEqual(answers[:3], ["keep-alive"] * 3)
            self.assertEqual(answers[3:], ["close"] * 3)                                # no room: honest about closing
            for s in socks:
                s.close()
        finally:
            srv.stop()

    def test_shutdown_with_idle_connections_is_prompt_and_clean(self):
        srv = Server(SF_WORKERS=2, SF_KEEPALIVE_IDLE_MS=60000)
        socks = []
        for _ in range(10):
            s = srv.connect()
            s.sendall(KA)
            self.assertEqual(read_one(s)[0], 200)
            socks.append(s)
        t0 = time.time()
        rc = srv.stop(timeout=5)
        self.assertEqual(rc, 0)
        self.assertLess(time.time() - t0, 3.0)
        self.assertIn('"event":"stopped"', srv.log())
        for s in socks:
            self.assertTrue(at_eof(s, within=1))
            s.close()

    def test_keepalive_can_be_switched_off(self):
        srv = Server(SF_KEEPALIVE_IDLE_MS=0)
        try:
            s = srv.connect()
            s.sendall(KA)
            self.assertEqual(read_one(s)[1]["connection"], "close")
            s.close()
        finally:
            srv.stop()


if __name__ == "__main__":
    unittest.main()
