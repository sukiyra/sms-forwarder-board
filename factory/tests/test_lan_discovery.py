import json
import socket
import socketserver
import threading
import time
import unittest
from dataclasses import replace
from http.server import BaseHTTPRequestHandler, HTTPServer

from factory import lan_discovery, lan_scanner
from factory.lan_discovery import (
    REQUEST_PREFIX,
    ScanInterface,
    broadcast_targets,
    is_anonymous_session_payload,
    is_brand_payload,
    parse_response,
    probe_legacy_http,
    scan_plan,
    swept_networks,
    sweep_targets,
)


NONCE = "0123456789abcdef"


def response(**changes):
    payload = {
        "protocol": 1,
        "product": "sms-forwarder-board",
        "nonce": NONCE,
        "firmware": "sukiyra-1.6.0",
        "ip": "192.168.31.8",
        "port": 80,
        "mac": "80:53:E0:B7:69:D8",
        "chipId": "D869B7E05380",
        "modem": "ML307A",
        "ota": True,
        "apMode": False,
    }
    payload.update(changes)
    return json.dumps(payload).encode()


class LanDiscoveryTests(unittest.TestCase):
    def test_valid_response(self):
        device = parse_response(response(), "192.168.31.8", NONCE)
        self.assertEqual(device.identity, "D869B7E05380")
        self.assertEqual(device.url, "http://192.168.31.8/")
        self.assertTrue(device.ota)
        self.assertFalse(device.legacy)

    def test_nonce_product_and_source_are_verified(self):
        with self.assertRaises(ValueError):
            parse_response(response(nonce="fedcba9876543210"), "192.168.31.8", NONCE)
        with self.assertRaises(ValueError):
            parse_response(response(product="other-device"), "192.168.31.8", NONCE)
        with self.assertRaises(ValueError):
            parse_response(response(), "192.168.31.9", NONCE)

    def test_odd_nonce_values_are_rejected_not_raised(self):
        # hmac.compare_digest raises TypeError for non-ASCII text; that must not escape.
        for nonce in ("0123456789abcdeé", 12345, None, ["x"], NONCE.upper()):
            with self.assertRaises(ValueError):
                parse_response(response(nonce=nonce), "192.168.31.8", NONCE)

    def test_public_and_malformed_identity_are_rejected(self):
        with self.assertRaises(ValueError):
            parse_response(response(ip="8.8.8.8"), "8.8.8.8", NONCE)
        with self.assertRaises(ValueError):
            parse_response(response(mac="not-a-mac"), "192.168.31.8", NONCE)
        with self.assertRaises(ValueError):
            parse_response(response(chipId="1234"), "192.168.31.8", NONCE)

    def test_broadcast_targets_include_limited_and_local_24(self):
        self.assertEqual(
            broadcast_targets("192.168.31.19"),
            ("255.255.255.255", "192.168.31.255"),
        )


class SweepPlanTests(unittest.TestCase):
    def test_sweep_covers_the_local_24_except_self(self):
        hosts = sweep_targets("192.168.31.111")
        self.assertEqual(len(hosts), 253)
        self.assertEqual(hosts[0], "192.168.31.1")
        self.assertEqual(hosts[-1], "192.168.31.254")
        for excluded in ("192.168.31.0", "192.168.31.111", "192.168.31.255"):
            self.assertNotIn(excluded, hosts)
        self.assertTrue(all(host.startswith("192.168.31.") for host in hosts))

    def test_only_rfc1918_addresses_are_swept(self):
        self.assertEqual(len(sweep_targets("10.18.18.240")), 253)
        self.assertEqual(len(sweep_targets("172.16.5.4")), 253)
        self.assertEqual(len(sweep_targets("172.31.0.9")), 253)
        for address in ("8.8.8.8", "100.64.1.2", "172.32.0.1", "169.254.3.4", "127.0.0.1", "0.0.0.0", "nonsense"):
            self.assertEqual(sweep_targets(address), (), address)

    def test_plan_for_two_local_networks(self):
        plan = scan_plan(["10.18.18.240", "192.168.31.111"])
        self.assertEqual([item.local_ip for item in plan], ["10.18.18.240", "192.168.31.111"])
        self.assertEqual(swept_networks(plan), ["10.18.18.0/24", "192.168.31.0/24"])
        self.assertEqual(plan[1].broadcasts, ("255.255.255.255", "192.168.31.255"))
        self.assertEqual(len(plan[0].hosts) + len(plan[1].hosts), 506)

    def test_plan_sweeps_a_shared_24_once(self):
        plan = scan_plan(["192.168.31.111", "192.168.31.112"])
        self.assertEqual(len(plan[0].hosts), 253)
        self.assertEqual(plan[1].hosts, ())
        self.assertEqual(swept_networks(plan), ["192.168.31.0/24"])

    def test_plan_without_sweep_or_addresses(self):
        plan = scan_plan(["192.168.31.111"], sweep=False)
        self.assertEqual(plan[0].hosts, ())
        self.assertEqual(swept_networks(plan), [])
        fallback = scan_plan([])
        self.assertEqual(fallback, [ScanInterface(local_ip="0.0.0.0", broadcasts=("255.255.255.255",))])
        public = scan_plan(["203.0.113.5"])
        self.assertEqual(public[0].hosts, ())

    def test_estimate_scan_seconds(self):
        one = scan_plan(["192.168.31.111"])
        two = scan_plan(["10.18.18.240", "192.168.31.111"])
        self.assertEqual(lan_discovery.estimate_scan_seconds(one, 3.5), 4)
        self.assertEqual(lan_discovery.estimate_scan_seconds(two, 3.5), 6)
        self.assertEqual(lan_discovery.estimate_scan_seconds(one, 3.5, legacy=False), 4)
        self.assertEqual(lan_discovery.estimate_scan_seconds(scan_plan(["192.168.31.111"], sweep=False), 3.5), 4)
        self.assertEqual(lan_discovery.estimate_scan_seconds(scan_plan([]), 0.5), 1)


class LegacyFingerprintTests(unittest.TestCase):
    def test_brand_payload(self):
        self.assertTrue(is_brand_payload({"ok": True, "title": "短信转发", "sub": ""}))
        for payload in (
            {"ok": 1, "title": "a", "sub": "b"},
            {"ok": True, "title": "a"},
            {"ok": True, "title": "a", "sub": "b", "extra": 1},
            {"ok": True, "title": None, "sub": "b"},
            {"ok": True, "title": "x" * 300, "sub": "b"},
            ["ok", "title", "sub"],
            None,
        ):
            self.assertFalse(is_brand_payload(payload), payload)

    def test_anonymous_session_payload(self):
        self.assertTrue(is_anonymous_session_payload({"authenticated": False}))
        for payload in ({"authenticated": 0}, {"authenticated": True}, {}, {"authenticated": False, "user": "x"}, None):
            self.assertFalse(is_anonymous_session_payload(payload), payload)

    def test_legacy_json_reports_unknown_fields_as_null(self):
        device = lan_discovery.DiscoveredDevice(
            "192.168.31.77", 80, "", "", "未知", "未知", False, False, via="http"
        )
        data = device.to_dict()
        for key in ("mac", "chip_id", "firmware", "modem", "ota", "ap_mode", "phone", "phone_source"):
            self.assertIsNone(data[key], key)
        self.assertEqual(data["via"], "http")
        self.assertEqual(data["url"], "http://192.168.31.77/")
        current = parse_response(response(), "192.168.31.8", NONCE).to_dict()
        self.assertEqual(current["via"], "udp")
        self.assertIs(current["ota"], True)
        self.assertIsNone(current["phone"])  # firmware up to v1.7.1 does not report it


class PhoneNumberTests(unittest.TestCase):
    def test_reported_number_and_source(self):
        device = parse_response(response(phone="+8613800138000", phoneSource="sim"), "192.168.31.8", NONCE)
        self.assertEqual((device.phone, device.phone_source), ("+8613800138000", "sim"))
        self.assertEqual(device.to_dict()["phone"], "+8613800138000")
        manual = parse_response(response(phone="13800138000", phoneSource="manual"), "192.168.31.8", NONCE)
        self.assertEqual((manual.phone, manual.phone_source), ("13800138000", "manual"))
        unknown_source = parse_response(response(phone="10086", phoneSource="guess"), "192.168.31.8", NONCE)
        self.assertEqual((unknown_source.phone, unknown_source.phone_source), ("10086", ""))

    def test_older_firmware_reports_no_number(self):
        device = parse_response(response(), "192.168.31.8", NONCE)
        self.assertIsNone(device.phone)
        self.assertIsNone(device.phone_source)

    def test_bad_number_keeps_the_device(self):
        for bad in ("", "12", "+1", "+86 138", "138-0013", "\uff11\uff13\uff18", "1" * 25, "+" + "1" * 24,
                    "13800138000\n", 13800138000, None, ["1"], True):
            device = parse_response(response(phone=bad, phoneSource="sim"), "192.168.31.8", NONCE)
            self.assertEqual((device.phone, device.phone_source), ("", ""), repr(bad))
            self.assertEqual(device.chip_id, "D869B7E05380")

    def test_phone_label(self):
        base = parse_response(response(), "192.168.31.8", NONCE)
        self.assertEqual(lan_scanner.phone_label(base), "需升级固件")
        self.assertEqual(lan_scanner.phone_label(replace(base, phone="", phone_source="")), "未设置")
        self.assertEqual(
            lan_scanner.phone_label(replace(base, phone="", phone_source="", ap_mode=True)), "热点模式不显示"
        )
        self.assertEqual(lan_scanner.phone_label(replace(base, phone="+8613800138000", phone_source="sim")),
                         "+8613800138000")
        self.assertEqual(lan_scanner.phone_label(replace(base, phone="13800138000", phone_source="manual")),
                         "13800138000（手动）")
        legacy = lan_discovery.DiscoveredDevice("192.168.31.77", 80, "", "", "未知", "未知", False, False, via="http")
        self.assertEqual(lan_scanner.phone_label(legacy), "未知")


# ---------------------------------------------------------------------------------------------
# End-to-end scans against simulated boards. Everything binds to and sends to 127.0.0.x only;
# nothing leaves this machine.

CHIPS = {
    "127.0.0.2": "0000000000A2",
    "127.0.0.3": "0000000000A3",
    "127.0.0.7": "0000000000A7",
    "127.0.0.9": "0000000000A9",
}
BOARD_ROUTES = {
    "/api/brand": {"ok": True, "title": "短信转发器", "sub": "SMS Forwarder"},
    "/api/session": {"authenticated": False},
}


class FakeUdpBoard:
    """Answers discovery requests like code/discovery.cpp (exact length, hex nonce, 250 ms limit).

    ``ignore_first`` drops the first request, like a board whose Wi-Fi was dozing.
    """

    def __init__(self, address, port, answer=True, ignore_first=False, extra=None):
        self.address = address
        self.extra = dict(extra or {})
        self.answer = answer
        self.ignore_next = ignore_first
        self.requests = 0
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind((address, port))
        self.sock.settimeout(0.1)
        self.port = self.sock.getsockname()[1]
        self.stop = threading.Event()
        self.last_reply = 0.0
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def run(self):
        while not self.stop.is_set():
            try:
                data, remote = self.sock.recvfrom(256)
            except OSError:
                continue
            text = data.decode("ascii", "replace")
            if len(data) != len(REQUEST_PREFIX) + 16 or not text.startswith(REQUEST_PREFIX):
                continue
            self.requests += 1
            if self.ignore_next:
                self.ignore_next = False
                continue
            if not self.answer or time.monotonic() - self.last_reply < 0.25:
                continue
            chip = CHIPS[self.address]
            payload = {
                "protocol": 1,
                "product": "sms-forwarder-board",
                "nonce": text[len(REQUEST_PREFIX):],
                "firmware": "sukiyra-1.7.0",
                "ip": self.address,
                "port": 80,
                "mac": ":".join(chip[i:i + 2] for i in range(0, 12, 2)),
                "chipId": chip,
                "modem": "ML307A",
                "ota": True,
                "apMode": False,
            }
            payload.update(self.extra)
            self.sock.sendto(json.dumps(payload).encode(), remote)
            self.last_reply = time.monotonic()

    def close(self):
        self.stop.set()
        self.thread.join(1)
        self.sock.close()


class LoopbackHTTPServer(HTTPServer):
    def server_bind(self):
        # HTTPServer.server_bind does a reverse DNS lookup (getfqdn), which takes seconds on
        # Windows for 127.0.0.x aliases.
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]


def make_http_handler(routes, hits, delay=0.0):
    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            hits.append((self.server.server_address[0], self.path))
            if delay:
                time.sleep(delay)
            body = routes.get(self.path)
            if body is None:
                self.send_error(404)
                return
            data = json.dumps(body).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *_args):
            pass

    return Handler


def free_port_pair(addresses, kind):
    """A port number free on every address in ``addresses`` (loopback only)."""
    for _ in range(50):
        probe = socket.socket(socket.AF_INET, kind)
        probe.bind((addresses[0], 0))
        port = probe.getsockname()[1]
        probe.close()
        ok = True
        for address in addresses:
            test = socket.socket(socket.AF_INET, kind)
            try:
                test.bind((address, port))
            except OSError:
                ok = False
            finally:
                test.close()
        if ok:
            return port
    raise RuntimeError("no free loopback port")


class SimulatedLanScanTests(unittest.TestCase):
    """127.0.0.2/.3: current firmware (UDP; .2 also serves HTTP). 127.0.0.4: old firmware
    (HTTP only, ignores UDP). 127.0.0.5: some other web server. 127.0.0.6: nothing listening."""

    def setUp(self):
        self.udp_port = free_port_pair(["127.0.0.2", "127.0.0.3", "127.0.0.4"], socket.SOCK_DGRAM)
        self.boards = [FakeUdpBoard("127.0.0.2", self.udp_port), FakeUdpBoard("127.0.0.3", self.udp_port)]
        self.silent = FakeUdpBoard("127.0.0.4", self.udp_port, answer=False)
        self.http_port = free_port_pair(["127.0.0.2", "127.0.0.4", "127.0.0.5"], socket.SOCK_STREAM)
        self.hits = []
        other_routes = {"/api/brand": {"ok": True, "title": "router"}, "/api/session": {"authenticated": False}}
        self.servers = []
        for address, routes in (("127.0.0.2", BOARD_ROUTES), ("127.0.0.4", BOARD_ROUTES), ("127.0.0.5", other_routes)):
            server = LoopbackHTTPServer((address, self.http_port), make_http_handler(routes, self.hits))
            threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True).start()
            self.servers.append(server)

    def tearDown(self):
        for server in self.servers:
            server.shutdown()
            server.server_close()
        for board in [*self.boards, self.silent]:
            board.close()

    def plan(self):
        hosts = ("127.0.0.2", "127.0.0.3", "127.0.0.4", "127.0.0.5", "127.0.0.6")
        return [ScanInterface(local_ip="127.0.0.1", broadcasts=(), hosts=hosts, network="127.0.0.0/29")]

    def test_sweep_finds_udp_and_legacy_boards(self):
        reported = []
        started = time.monotonic()
        devices = lan_discovery._run_scan(
            self.plan(), 1.5, reported.append, None, discovery_port=self.udp_port, legacy_port=self.http_port
        )
        elapsed = time.monotonic() - started
        self.assertEqual([d.ip for d in devices], ["127.0.0.2", "127.0.0.3", "127.0.0.4"])
        by_ip = {d.ip: d for d in devices}
        self.assertEqual(by_ip["127.0.0.2"].chip_id, "0000000000A2")
        self.assertEqual(by_ip["127.0.0.3"].firmware, "sukiyra-1.7.0")
        self.assertFalse(by_ip["127.0.0.2"].legacy)
        legacy = by_ip["127.0.0.4"]
        self.assertTrue(legacy.legacy)
        self.assertEqual(legacy.identity, "127.0.0.4")
        self.assertEqual(legacy.url, f"http://127.0.0.4:{self.http_port}/")
        # every device reported exactly once, legacy ones after the UDP ones
        self.assertEqual(sorted(d.ip for d in reported), ["127.0.0.2", "127.0.0.3", "127.0.0.4"])
        self.assertEqual(reported[-1].ip, "127.0.0.4")
        # unicast reached the silent old-firmware board too, at least twice (two passes)
        self.assertGreaterEqual(self.silent.requests, 2)
        # 127.0.0.2 answered UDP before the HTTP phase, so it was not probed over HTTP
        self.assertNotIn(("127.0.0.2", "/api/brand"), self.hits)
        # bounded: UDP window + HTTP phase for 5 hosts
        self.assertLess(elapsed, 1.5 + lan_discovery.LEGACY_CONNECT_TIMEOUT + 2 * lan_discovery.LEGACY_READ_TIMEOUT + 1)
        # JSON output keeps working with the new field
        self.assertEqual(legacy.to_dict()["via"], "http")

    def test_without_legacy_probe_only_udp_boards(self):
        devices = lan_discovery._run_scan(
            self.plan(), 0.8, None, None, discovery_port=self.udp_port, legacy_port=None
        )
        self.assertEqual([d.ip for d in devices], ["127.0.0.2", "127.0.0.3"])
        self.assertEqual(self.hits, [])

    def test_cancel_stops_quickly(self):
        flag = threading.Event()
        threading.Timer(0.3, flag.set).start()
        started = time.monotonic()
        lan_discovery._run_scan(
            self.plan(), 10, None, flag.is_set, discovery_port=self.udp_port, legacy_port=self.http_port
        )
        self.assertLess(time.monotonic() - started, 1.5)

    def test_probe_legacy_http_rejects_other_servers(self):
        self.assertIsNotNone(probe_legacy_http("127.0.0.4", self.http_port))
        self.assertIsNone(probe_legacy_http("127.0.0.5", self.http_port))
        self.assertIsNone(probe_legacy_http("127.0.0.6", self.http_port, connect_timeout=0.5))


class LateAndSlowBoardTests(unittest.TestCase):
    """Timing corner cases, each against its own loopback board."""

    def http_board(self, address, port, delay=0.0):
        hits = []
        server = LoopbackHTTPServer((address, port), make_http_handler(BOARD_ROUTES, hits, delay))
        threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        return hits

    def udp_board(self, address, port, **options):
        board = FakeUdpBoard(address, port, **options)
        self.addCleanup(board.close)
        return board

    def test_board_whose_udp_answer_comes_after_its_http_check_is_listed_once(self):
        udp_port = free_port_pair(["127.0.0.7"], socket.SOCK_DGRAM)
        http_port = free_port_pair(["127.0.0.7"], socket.SOCK_STREAM)
        board = self.udp_board("127.0.0.7", udp_port, ignore_first=True)  # misses pass 1
        hits = self.http_board("127.0.0.7", http_port)
        plan = [ScanInterface("127.0.0.1", (), ("127.0.0.7",), "127.0.0.7/32")]
        reported = []
        devices = lan_discovery._run_scan(
            plan, 2.0, reported.append, None, discovery_port=udp_port, legacy_port=http_port
        )
        # the HTTP check saw it first (silent in pass 1), then it answered pass 2 over UDP
        self.assertIn(("127.0.0.7", "/api/brand"), hits)
        self.assertGreaterEqual(board.requests, 2)
        self.assertEqual([(d.ip, d.via, d.chip_id) for d in devices], [("127.0.0.7", "udp", "0000000000A7")])
        self.assertEqual([(d.ip, d.via) for d in reported], [("127.0.0.7", "udp")])

    def test_scan_reports_the_board_number(self):
        udp_port = free_port_pair(["127.0.0.9"], socket.SOCK_DGRAM)
        self.udp_board("127.0.0.9", udp_port, extra={"phone": "+8613800138000", "phoneSource": "manual"})
        plan = [ScanInterface("127.0.0.1", (), ("127.0.0.9",), "127.0.0.9/32")]
        devices = lan_discovery._run_scan(plan, 0.6, None, None, discovery_port=udp_port, legacy_port=None)
        self.assertEqual([(d.ip, d.phone, d.phone_source) for d in devices],
                         [("127.0.0.9", "+8613800138000", "manual")])
        self.assertEqual(lan_scanner.phone_label(devices[0]), "+8613800138000（手动）")

    def test_slow_old_board_is_collected_after_the_timeout(self):
        udp_port = free_port_pair(["127.0.0.8"], socket.SOCK_DGRAM)  # nothing listens: old firmware
        http_port = free_port_pair(["127.0.0.8"], socket.SOCK_STREAM)
        hits = self.http_board("127.0.0.8", http_port, delay=0.7)
        plan = [ScanInterface("127.0.0.1", (), ("127.0.0.8",), "127.0.0.8/32")]
        started = time.monotonic()
        devices = lan_discovery._run_scan(plan, 0.6, None, None, discovery_port=udp_port, legacy_port=http_port)
        elapsed = time.monotonic() - started
        self.assertEqual([(d.ip, d.via) for d in devices], [("127.0.0.8", "http")])
        self.assertEqual([path for _, path in hits], ["/api/brand", "/api/session"])
        self.assertGreater(elapsed, 0.6 + 0.7)  # kept waiting for the HTTP check
        self.assertLess(
            elapsed,
            0.6 + lan_discovery.LEGACY_SLACK + lan_discovery.LEGACY_CONNECT_TIMEOUT + 2 * lan_discovery.LEGACY_READ_TIMEOUT,
        )

    def test_short_timeout_still_sends_both_passes_to_every_host(self):
        udp_port = free_port_pair(["127.0.0.254"], socket.SOCK_DGRAM)
        last = self.udp_board("127.0.0.254", udp_port, answer=False)  # last host of a /24
        hosts = tuple(f"127.0.0.{i}" for i in range(2, 255))
        plan = [ScanInterface("127.0.0.1", (), hosts, "127.0.0.0/24")]
        lan_discovery._run_scan(plan, 0.5, None, None, discovery_port=udp_port, legacy_port=None)
        self.assertEqual(last.requests, 2)


# ---------------------------------------------------------------------------------------------
# HTTP parsing edge cases against a raw TCP server on 127.0.0.1.

BRAND_BODY = json.dumps(BOARD_ROUTES["/api/brand"], ensure_ascii=False).encode()
SESSION_BODY = b'{"authenticated":false}'


def raw_http(body, status="200 OK", headers=(), length=True):
    lines = [f"HTTP/1.1 {status}", "Content-Type: application/json", *headers]
    if length is True:
        lines.append(f"Content-Length: {len(body)}")
    elif length is not None:
        lines.append(f"Content-Length: {length}")
    return ("\r\n".join(lines) + "\r\n\r\n").encode("ascii") + body


class RawHttpServer:
    """Answers GET <path> with routes[path] byte for byte (404 otherwise)."""

    def __init__(self, routes, drip=0.0, keep_open=0.0):
        self.routes = routes
        self.drip = drip
        self.keep_open = keep_open
        self.paths = []
        self.stop = threading.Event()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(8)
        self.sock.settimeout(0.1)
        self.port = self.sock.getsockname()[1]
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        while not self.stop.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            threading.Thread(target=self.handle, args=(conn,), daemon=True).start()

    def handle(self, conn):
        try:
            conn.settimeout(2)
            request = b""
            while b"\r\n\r\n" not in request:
                chunk = conn.recv(1024)
                if not chunk:
                    return
                request += chunk
            path = request.split(b" ", 2)[1].decode("ascii", "replace")
            self.paths.append(path)
            reply = self.routes.get(path, raw_http(b"{}", "404 Not Found"))
            if self.drip:
                for index in range(len(reply)):
                    if self.stop.is_set():
                        return
                    conn.sendall(reply[index:index + 1])
                    time.sleep(self.drip)
            else:
                conn.sendall(reply)
            if self.keep_open:
                self.stop.wait(self.keep_open)
        except OSError:
            pass
        finally:
            conn.close()

    def close(self):
        self.stop.set()
        self.sock.close()


class HttpFingerprintEdgeTests(unittest.TestCase):
    def serve(self, routes, **options):
        server = RawHttpServer(routes, **options)
        self.addCleanup(server.close)
        return server

    def get(self, server, path="/api/brand", read_timeout=1.0):
        return lan_discovery._http_get_json("127.0.0.1", server.port, path, 0.5, read_timeout)

    def test_board_is_recognised(self):
        server = self.serve({"/api/brand": raw_http(BRAND_BODY), "/api/session": raw_http(SESSION_BODY)})
        device = probe_legacy_http("127.0.0.1", server.port)
        self.assertIsNotNone(device)
        self.assertTrue(device.legacy)
        self.assertEqual(server.paths, ["/api/brand", "/api/session"])

    def test_error_status_is_rejected(self):
        server = self.serve({"/api/brand": raw_http(BRAND_BODY, "404 Not Found")})
        self.assertIsNone(self.get(server))

    def test_chunked_body_is_rejected(self):
        chunked = b"%x\r\n%s\r\n0\r\n\r\n" % (len(BRAND_BODY), BRAND_BODY)
        server = self.serve(
            {"/api/brand": raw_http(chunked, headers=("Transfer-Encoding: chunked",), length=None)}
        )
        self.assertIsNone(self.get(server))

    def test_body_shorter_than_content_length_is_rejected(self):
        server = self.serve({"/api/brand": raw_http(BRAND_BODY, length=len(BRAND_BODY) + 40)})
        self.assertIsNone(self.get(server))

    def test_conflicting_content_lengths_are_rejected(self):
        server = self.serve({"/api/brand": raw_http(BRAND_BODY, headers=("Content-Length: 3",))})
        self.assertIsNone(self.get(server))

    def test_oversized_body_is_rejected(self):
        big = json.dumps({"ok": True, "title": "x" * 5000, "sub": ""}).encode()
        self.assertIsNone(self.get(self.serve({"/api/brand": raw_http(big)})))
        self.assertIsNone(self.get(self.serve({"/api/brand": raw_http(big, length=None)})))

    def test_trickling_server_is_bounded_by_the_read_timeout(self):
        server = self.serve({"/api/brand": raw_http(BRAND_BODY)}, drip=0.05)
        started = time.monotonic()
        self.assertIsNone(self.get(server, read_timeout=0.5))
        self.assertLess(time.monotonic() - started, 1.2)

    def test_connection_left_open_after_a_complete_body(self):
        server = self.serve({"/api/brand": raw_http(BRAND_BODY)}, keep_open=5)
        started = time.monotonic()
        self.assertEqual(self.get(server, read_timeout=3.0), BOARD_ROUTES["/api/brand"])
        self.assertLess(time.monotonic() - started, 1.0)

    def test_body_without_content_length_read_until_close(self):
        server = self.serve({"/api/brand": raw_http(BRAND_BODY, length=None)})
        self.assertEqual(self.get(server), BOARD_ROUTES["/api/brand"])

    def test_title_cut_inside_a_character_is_still_a_board(self):
        # Firmware before v1.7.0 cut the title by bytes, which can leave half a UTF-8 character.
        title = "1号短信转发器（客厅）".encode()[:24]
        brand = b'{"ok":true,"title":"' + title + b'","sub":"SMS"}'
        with self.assertRaises(UnicodeDecodeError):
            brand.decode("utf-8")
        server = self.serve({"/api/brand": raw_http(brand), "/api/session": raw_http(SESSION_BODY)})
        self.assertIsNotNone(probe_legacy_http("127.0.0.1", server.port))

    def test_logged_in_session_or_missing_session_api_is_not_a_board(self):
        logged_in = self.serve(
            {"/api/brand": raw_http(BRAND_BODY), "/api/session": raw_http(b'{"authenticated":true}')}
        )
        self.assertIsNone(probe_legacy_http("127.0.0.1", logged_in.port))
        brand_only = self.serve({"/api/brand": raw_http(BRAND_BODY)})
        self.assertIsNone(probe_legacy_http("127.0.0.1", brand_only.port))
        self.assertEqual(brand_only.paths, ["/api/brand", "/api/session"])


if __name__ == "__main__":
    unittest.main()
