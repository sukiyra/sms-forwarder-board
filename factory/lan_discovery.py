#!/usr/bin/env python3
"""UDP discovery protocol used by the SMS Forwarder LAN scanner.

A scan combines three probes:

1. UDP discovery broadcasts (limited and /24 directed) on every local IPv4 address.
2. The same UDP discovery request sent unicast to every host of the /24 around each local
   private (RFC 1918) address, so devices are found even where routers or Wi-Fi access points
   drop broadcasts.
3. For hosts of that sweep that did not answer UDP, a read-only HTTP fingerprint
   (GET /api/brand and GET /api/session, both unauthenticated) that recognises boards whose
   firmware predates the discovery protocol (added in v1.6.0).
"""

from __future__ import annotations

import collections
import hmac
import ipaddress
import json
import math
import queue
import re
import secrets
import select
import socket
import threading
import time
from dataclasses import asdict, dataclass
from typing import Callable, Iterable, Iterator


DISCOVERY_PORT = 37888
REQUEST_PREFIX = "SMS_FORWARDER_DISCOVER_V1 "
PRODUCT = "sms-forwarder-board"
MAX_RESPONSE_SIZE = 2048
MAC_PATTERN = re.compile(r"^(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}$")
CHIP_ID_PATTERN = re.compile(r"^[0-9A-Fa-f]{12}$")
NONCE_PATTERN = re.compile(r"[0-9a-f]{16}")
# The board's own number ("本机号码"), as the firmware validates it: digits with an optional
# leading "+", 3-24 characters in all.
PHONE_PATTERN = re.compile(r"\+[0-9]{2,23}|[0-9]{3,24}")
PHONE_SOURCES = frozenset({"sim", "manual"})

# Only RFC 1918 networks are swept host by host; anything else (public addresses, CGNAT,
# VPN-assigned ranges outside RFC 1918) gets broadcasts only.
SWEEP_NETWORKS = tuple(
    ipaddress.ip_network(value) for value in ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")
)
# The adapter's real prefix is not available from the standard library, so the sweep covers the
# /24 around each address (the usual home and office layout, and what the broadcasts assume).
SWEEP_PREFIX = 24

BROADCAST_INTERVAL = 0.75
UNICAST_BURST = 16  # requests per burst; a /24 pass takes about 0.5 s
UNICAST_GAP = 0.03
SWEEP_PASSES = 2
REPLY_WINDOW = 0.5  # time for answers after a sweep pass has been sent
SELECT_INTERVAL = 0.12

LEGACY_HTTP_PORT = 80
LEGACY_WORKERS = 128
LEGACY_CONNECT_TIMEOUT = 1.0
LEGACY_READ_TIMEOUT = 1.5
LEGACY_SLACK = 3.0
LEGACY_FIRMWARE = "未知"
LEGACY_MODEM = "未知"


@dataclass(frozen=True)
class DiscoveredDevice:
    ip: str
    port: int
    mac: str
    chip_id: str
    firmware: str
    modem: str
    ota: bool
    ap_mode: bool
    # "udp": answered the discovery protocol; "http": only recognised by the HTTP fingerprint
    # (firmware before v1.6.0), so MAC, chip ID, firmware, modem and OTA support are unknown.
    via: str = "udp"
    # The board's own number: the SIM's (AT+CNUM) or one typed on its settings page.
    # None = not reported (firmware up to v1.7.1, or found over HTTP); "" = none to show.
    phone: str | None = None
    phone_source: str | None = None  # "sim", "manual", "" or None (as for phone)

    @property
    def identity(self) -> str:
        return self.chip_id or self.mac or self.ip

    @property
    def url(self) -> str:
        suffix = "" if self.port == 80 else f":{self.port}"
        return f"http://{self.ip}{suffix}/"

    @property
    def legacy(self) -> bool:
        return self.via == "http"

    def to_dict(self) -> dict[str, object]:
        result: dict[str, object] = asdict(self)
        if self.legacy:
            # Old firmware does not report these; null rather than a made-up value.
            for key in ("mac", "chip_id", "firmware", "modem", "ota", "ap_mode", "phone", "phone_source"):
                result[key] = None
        result["url"] = self.url
        return result


@dataclass(frozen=True)
class ScanInterface:
    """One local IPv4 address to scan from."""

    local_ip: str
    broadcasts: tuple[str, ...]
    hosts: tuple[str, ...] = ()  # unicast sweep and legacy HTTP probe targets
    network: str = ""  # swept network, for display


def _short_text(value: object, limit: int = 64) -> str:
    text = str(value or "").strip()
    if not text or len(text) > limit or any(ord(char) < 32 for char in text):
        raise ValueError("invalid discovery text field")
    return text


def _reported_phone(payload: dict) -> tuple[str | None, str | None]:
    """(phone, source) from a discovery reply; (None, None) when the firmware does not report it.

    A malformed number only drops the number, never the device.
    """
    if "phone" not in payload:
        return None, None
    phone = payload.get("phone")
    if not isinstance(phone, str) or not PHONE_PATTERN.fullmatch(phone):
        return "", ""
    source = payload.get("phoneSource")
    return phone, source if source in PHONE_SOURCES else ""


def _ip_sort_key(value: str) -> tuple[int, ...]:
    return tuple(int(part) for part in value.split("."))


def parse_response(data: bytes, source_ip: str, expected_nonce: str) -> DiscoveredDevice:
    if not data or len(data) > MAX_RESPONSE_SIZE:
        raise ValueError("invalid discovery response size")
    if not NONCE_PATTERN.fullmatch(expected_nonce):
        raise ValueError("invalid discovery nonce")
    payload = json.loads(data.decode("utf-8", errors="strict"))
    if not isinstance(payload, dict):
        raise ValueError("discovery response is not an object")
    if payload.get("protocol") != 1 or payload.get("product") != PRODUCT:
        raise ValueError("incompatible discovery response")
    nonce = payload.get("nonce")
    # hmac.compare_digest raises TypeError on non-ASCII text, so check the shape first.
    if not isinstance(nonce, str) or not NONCE_PATTERN.fullmatch(nonce):
        raise ValueError("discovery nonce mismatch")
    if not hmac.compare_digest(nonce, expected_nonce):
        raise ValueError("discovery nonce mismatch")

    source = ipaddress.ip_address(source_ip)
    reported = ipaddress.ip_address(str(payload.get("ip", "")))
    if source.version != 4 or reported != source or not reported.is_private:
        raise ValueError("discovery source address mismatch")
    port = payload.get("port")
    if not isinstance(port, int) or isinstance(port, bool) or not 1 <= port <= 65535:
        raise ValueError("invalid management port")
    mac = _short_text(payload.get("mac"), 17).upper()
    chip_id = _short_text(payload.get("chipId"), 12).upper()
    if not MAC_PATTERN.fullmatch(mac) or not CHIP_ID_PATTERN.fullmatch(chip_id):
        raise ValueError("invalid device identity")
    if not isinstance(payload.get("ota"), bool) or not isinstance(payload.get("apMode"), bool):
        raise ValueError("invalid device capability flags")
    phone, phone_source = _reported_phone(payload)
    return DiscoveredDevice(
        ip=str(reported),
        port=port,
        mac=mac,
        chip_id=chip_id,
        firmware=_short_text(payload.get("firmware")),
        modem=_short_text(payload.get("modem")),
        ota=payload["ota"],
        ap_mode=payload["apMode"],
        phone=phone,
        phone_source=phone_source,
    )


def local_ipv4_addresses() -> list[str]:
    addresses: set[str] = set()
    try:
        for item in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET, socket.SOCK_DGRAM):
            addresses.add(item[4][0])
    except OSError:
        pass
    # A UDP connect selects the system's preferred route without sending data.
    probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        probe.connect(("1.1.1.1", 53))
        addresses.add(probe.getsockname()[0])
    except OSError:
        pass
    finally:
        probe.close()
    result: list[str] = []
    for value in addresses:
        try:
            address = ipaddress.ip_address(value)
        except ValueError:
            continue
        if (
            address.version == 4
            and not address.is_loopback
            and not address.is_link_local
            and not address.is_unspecified
        ):
            result.append(str(address))
    return sorted(result, key=_ip_sort_key)


def broadcast_targets(local_ip: str) -> tuple[str, ...]:
    address = ipaddress.ip_address(local_ip)
    if address.version != 4 or address.is_loopback:
        raise ValueError("invalid local IPv4 address")
    # Limited broadcast covers the actual adapter mask. The /24 target also
    # handles Windows networks where limited broadcasts are filtered.
    octets = local_ip.split(".")
    return "255.255.255.255", ".".join((*octets[:3], "255"))


def sweep_network(local_ip: str) -> ipaddress.IPv4Network | None:
    """The network swept host by host from ``local_ip``, or None if it is not swept."""
    try:
        address = ipaddress.ip_address(local_ip)
    except ValueError:
        return None
    if address.version != 4 or not any(address in network for network in SWEEP_NETWORKS):
        return None
    return ipaddress.ip_network(f"{address}/{SWEEP_PREFIX}", strict=False)


def sweep_targets(local_ip: str) -> tuple[str, ...]:
    """Every host of the swept /24 except the local address, network and broadcast."""
    network = sweep_network(local_ip)
    if network is None:
        return ()
    return tuple(str(host) for host in network.hosts() if str(host) != local_ip)


def scan_plan(addresses: Iterable[str] | None = None, sweep: bool = True) -> list[ScanInterface]:
    """What to scan from each local address (all detected addresses by default)."""
    if addresses is None:
        addresses = local_ipv4_addresses()
    plan: list[ScanInterface] = []
    seen_networks: set[str] = set()
    for local_ip in addresses:
        hosts: tuple[str, ...] = ()
        network = sweep_network(local_ip) if sweep else None
        # Two addresses in the same /24 (for example a fixed and a DHCP address on one adapter)
        # would sweep the same hosts twice; the first address covers it.
        if network is not None and str(network) not in seen_networks:
            seen_networks.add(str(network))
            hosts = sweep_targets(local_ip)
        plan.append(
            ScanInterface(
                local_ip=local_ip,
                broadcasts=broadcast_targets(local_ip),
                hosts=hosts,
                network=str(network) if hosts else "",
            )
        )
    if not plan:
        plan.append(ScanInterface(local_ip="0.0.0.0", broadcasts=("255.255.255.255",)))
    return plan


def swept_networks(plan: Iterable[ScanInterface]) -> list[str]:
    return [item.network for item in plan if item.network]


def _sweep_pass_seconds(hosts: int) -> float:
    return math.ceil(hosts / UNICAST_BURST) * UNICAST_GAP


def estimate_scan_seconds(plan: Iterable[ScanInterface], timeout: float, legacy: bool = True) -> int:
    """Typical duration of discover_devices() for ``plan`` (dead hosts cost one connect timeout)."""
    hosts = sum(len(item.hosts) for item in plan)
    if not hosts:
        return math.ceil(timeout)
    pass_time = _sweep_pass_seconds(hosts)
    udp_end = max(timeout, max(timeout / 2, pass_time) + pass_time + REPLY_WINDOW)
    legacy_end = 0.0
    if legacy:
        rounds = math.ceil(hosts / LEGACY_WORKERS)
        legacy_end = pass_time + REPLY_WINDOW + rounds * LEGACY_CONNECT_TIMEOUT
    return math.ceil(max(udp_end, legacy_end))


# ---------------------------------------------------------------------------------------------
# Legacy HTTP fingerprint (firmware before v1.6.0 has no discovery protocol)


def _split_http_response(raw: bytes) -> tuple[int, int | None, bytes] | None:
    """(status, Content-Length or None, body so far); None if malformed or chunked."""
    head, separator, body = raw.partition(b"\r\n\r\n")
    if not separator:
        return None
    lines = head.split(b"\r\n")
    status = lines[0].split(None, 2)
    if len(status) < 2 or not status[0].startswith(b"HTTP/1.") or not status[1].isdigit():
        return None
    length: int | None = None
    for line in lines[1:]:
        name, _, value = line.partition(b":")
        name = name.strip().lower()
        if name == b"transfer-encoding":
            return None
        if name == b"content-length":
            value = value.strip()
            if not value.isdigit() or (length is not None and int(value) != length):
                return None
            length = int(value)
    return int(status[1]), length, body


def _http_response_complete(raw: bytearray) -> bool:
    parsed = _split_http_response(bytes(raw)) if b"\r\n\r\n" in raw else None
    return parsed is not None and parsed[1] is not None and len(parsed[2]) >= parsed[1]


def _http_get_json(
    host: str,
    port: int,
    path: str,
    connect_timeout: float = LEGACY_CONNECT_TIMEOUT,
    read_timeout: float = LEGACY_READ_TIMEOUT,
) -> object | None:
    """GET ``path`` over plain HTTP/1.0 and return the parsed JSON body, or None.

    Hand-rolled instead of http.client so the whole read is bounded by ``read_timeout`` even
    if a host trickles bytes, and so nothing but a small 200 JSON response is accepted.
    """
    try:
        conn = socket.create_connection((host, port), timeout=connect_timeout)
    except OSError:
        return None
    try:
        deadline = time.monotonic() + read_timeout
        conn.settimeout(read_timeout)
        conn.sendall(
            f"GET {path} HTTP/1.0\r\nHost: {host}\r\nAccept: application/json\r\n"
            "User-Agent: sms-forwarder-lan-scanner\r\nConnection: close\r\n\r\n".encode("ascii")
        )
        raw = bytearray()
        limit = MAX_RESPONSE_SIZE + 1024  # body plus headers
        while True:
            if len(raw) > limit:
                return None
            if _http_response_complete(raw):
                break  # a server that keeps the connection open is not a timeout
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return None
            conn.settimeout(remaining)
            chunk = conn.recv(4096)
            if not chunk:
                break
            raw += chunk
    except OSError:
        return None
    finally:
        conn.close()
    parsed = _split_http_response(bytes(raw))
    if parsed is None:
        return None
    status, length, body = parsed
    if status != 200:
        return None
    if length is not None:
        if length > len(body):
            return None
        body = body[:length]
    if not body or len(body) > MAX_RESPONSE_SIZE:
        return None
    try:
        # Lenient: firmware before v1.7.0 cut the brand title by bytes, which can leave half a
        # UTF-8 character in /api/brand. Only keys and value types are checked afterwards.
        return json.loads(body.decode("utf-8", errors="replace"))
    except (ValueError, RecursionError):
        return None


def is_brand_payload(payload: object) -> bool:
    """GET /api/brand: {"ok":true,"title":"...","sub":"..."} on every release since v1.3.0."""
    return (
        isinstance(payload, dict)
        and set(payload) == {"ok", "title", "sub"}
        and payload["ok"] is True
        and isinstance(payload["title"], str)
        and isinstance(payload["sub"], str)
        and len(payload["title"]) <= 256
        and len(payload["sub"]) <= 256
    )


def is_anonymous_session_payload(payload: object) -> bool:
    """GET /api/session without a session cookie: exactly {"authenticated":false}."""
    return isinstance(payload, dict) and payload == {"authenticated": False} and payload["authenticated"] is False


def probe_legacy_http(
    host: str,
    port: int = LEGACY_HTTP_PORT,
    connect_timeout: float = LEGACY_CONNECT_TIMEOUT,
    read_timeout: float = LEGACY_READ_TIMEOUT,
) -> DiscoveredDevice | None:
    """Recognise a board over HTTP without logging in; None if ``host`` is not one."""
    if not is_brand_payload(_http_get_json(host, port, "/api/brand", connect_timeout, read_timeout)):
        return None
    if not is_anonymous_session_payload(
        _http_get_json(host, port, "/api/session", connect_timeout, read_timeout)
    ):
        return None
    return DiscoveredDevice(
        ip=host,
        port=port,
        mac="",
        chip_id="",
        firmware=LEGACY_FIRMWARE,
        modem=LEGACY_MODEM,
        ota=False,
        ap_mode=False,
        via="http",
    )


class _LegacyProber:
    """Probes hosts over HTTP from daemon threads, so a stuck host never blocks the caller."""

    def __init__(
        self,
        hosts: Iterable[str],
        port: int,
        skip: Callable[[str], bool],
        workers: int = LEGACY_WORKERS,
    ) -> None:
        self.pending: queue.Queue[str] = queue.Queue()
        for host in hosts:
            self.pending.put(host)
        self.total = self.pending.qsize()
        self.results: queue.Queue[tuple[str, DiscoveredDevice | None]] = queue.Queue()
        self.completed = 0
        self.port = port
        self.skip = skip
        self.stopped = threading.Event()
        self.threads = [
            threading.Thread(target=self._work, name="lan-legacy-probe", daemon=True)
            for _ in range(max(0, min(workers, self.total)))
        ]
        for thread in self.threads:
            thread.start()

    @property
    def rounds(self) -> int:
        return math.ceil(self.total / len(self.threads)) if self.threads else 0

    @property
    def finished(self) -> bool:
        return self.completed >= self.total

    def _work(self) -> None:
        while not self.stopped.is_set():
            try:
                host = self.pending.get_nowait()
            except queue.Empty:
                return
            device = None
            if not self.skip(host):
                try:
                    device = probe_legacy_http(host, self.port)
                except Exception:  # never let one odd host kill a worker and stall the scan
                    device = None
            self.results.put((host, device))

    def collect(self) -> Iterator[tuple[str, DiscoveredDevice | None]]:
        while True:
            try:
                item = self.results.get_nowait()
            except queue.Empty:
                return
            self.completed += 1
            yield item

    def stop(self) -> None:
        self.stopped.set()


# ---------------------------------------------------------------------------------------------
# Scan


def _open_sockets(plan: Iterable[ScanInterface]) -> list[tuple[socket.socket, ScanInterface]]:
    result: list[tuple[socket.socket, ScanInterface]] = []
    for interface in plan:
        udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            udp.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
            udp.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            udp.bind((interface.local_ip, 0))
            udp.setblocking(False)
            result.append((udp, interface))
        except OSError:
            udp.close()
    if not result:
        raise RuntimeError("没有可用于扫描的 IPv4 网络接口")
    return result


def _receive(udp: socket.socket, nonce: str) -> Iterator[DiscoveredDevice]:
    # Bounded so a flood cannot starve sending; select() reports the socket again next round.
    for _ in range(256):
        try:
            data, source = udp.recvfrom(MAX_RESPONSE_SIZE + 1)
        except BlockingIOError:
            return
        except OSError:
            # Windows reports an ICMP "port unreachable" from an earlier unicast request as
            # ConnectionResetError on the next receive; skip it and keep reading.
            continue
        try:
            yield parse_response(data, source[0], nonce)
        except (UnicodeError, ValueError, TypeError, RecursionError):
            continue


def _run_scan(
    plan: list[ScanInterface],
    timeout: float,
    on_device: Callable[[DiscoveredDevice], None] | None,
    cancelled: Callable[[], bool] | None,
    *,
    discovery_port: int = DISCOVERY_PORT,
    legacy_port: int | None = LEGACY_HTTP_PORT,
) -> list[DiscoveredDevice]:
    nonce = secrets.token_hex(8)
    request = (REQUEST_PREFIX + nonce).encode("ascii")
    bound = _open_sockets(plan)
    devices: dict[str, DiscoveredDevice] = {}
    answered: set[str] = set()
    answered_lock = threading.Lock()

    def has_answered(host: str) -> bool:
        with answered_lock:
            return host in answered

    sweep = [(udp, host) for udp, interface in bound for host in interface.hosts]
    start = time.monotonic()
    deadline = start + timeout
    next_broadcast = start

    # Unicast sweep: pass 1 at once, each further pass once the previous one has been sent and no
    # earlier than half the timeout, so every host is asked twice, well apart (a request can be
    # lost while the PC resolves the host's MAC address or the device's Wi-Fi dozes). Passes are
    # always sent in full, even past ``timeout``: a host must be asked over UDP before the HTTP
    # check may call it old firmware.
    passes_left = SWEEP_PASSES if sweep else 0
    next_pass_at = start
    unicast: collections.deque[tuple[socket.socket, str]] = collections.deque()
    next_unicast = start
    first_pass_sent_at: float | None = None
    last_pass_sent_at: float | None = None
    # Safety net if sends keep failing with a full buffer: stop sweeping after this.
    sweep_cap = deadline + 4 * SWEEP_PASSES * _sweep_pass_seconds(len(sweep)) + 2.0

    # Legacy HTTP check: starts once pass 1 has been sent and answered, for hosts still silent.
    legacy_hosts = [host for _, host in sweep] if legacy_port else []
    prober: _LegacyProber | None = None
    legacy_deadline = 0.0
    legacy_found: dict[str, DiscoveredDevice] = {}

    try:
        while True:
            if cancelled and cancelled():
                break
            now = time.monotonic()

            if (unicast or passes_left) and now >= sweep_cap:
                unicast.clear()
                passes_left = 0
                last_pass_sent_at = now
                if first_pass_sent_at is None:
                    first_pass_sent_at = now
            if not unicast and passes_left and now >= next_pass_at:
                unicast.extend(sweep)
                passes_left -= 1
            if unicast and now >= next_unicast:
                for _ in range(UNICAST_BURST):
                    if not unicast:
                        break
                    udp, host = unicast.popleft()
                    try:
                        udp.sendto(request, (host, discovery_port))
                    except BlockingIOError:
                        unicast.appendleft((udp, host))  # send buffer full: retry next burst
                        break
                    except OSError:
                        pass  # e.g. host unreachable; the next pass retries
                next_unicast = now + UNICAST_GAP
                if not unicast:
                    last_pass_sent_at = now
                    if first_pass_sent_at is None:
                        first_pass_sent_at = now
                    next_pass_at = max(start + timeout / 2, now)

            sweeping = bool(unicast) or passes_left > 0
            udp_done = (
                now >= deadline
                and not sweeping
                and (last_pass_sent_at is None or now >= last_pass_sent_at + REPLY_WINDOW)
            )
            if not udp_done and now >= next_broadcast:
                for udp, interface in bound:
                    for target in interface.broadcasts:
                        try:
                            udp.sendto(request, (target, discovery_port))
                        except OSError:
                            pass
                next_broadcast = now + BROADCAST_INTERVAL

            if (
                legacy_hosts
                and prober is None
                and first_pass_sent_at is not None
                and now >= first_pass_sent_at + REPLY_WINDOW
            ):
                prober = _LegacyProber(legacy_hosts, legacy_port, has_answered)
                legacy_deadline = time.monotonic() + LEGACY_SLACK + prober.rounds * (
                    LEGACY_CONNECT_TIMEOUT + 2 * LEGACY_READ_TIMEOUT
                )
            if prober is not None:
                for host, device in prober.collect():
                    if device is not None:
                        legacy_found[host] = device
            legacy_done = not legacy_hosts or (
                prober is not None and (prober.finished or now >= legacy_deadline)
            )
            if udp_done and legacy_done:
                break

            wait = SELECT_INTERVAL
            if unicast:
                wait = min(wait, max(0.0, next_unicast - now))
            if not udp_done:
                wait = min(wait, max(0.0, next_broadcast - now))
                if now < deadline:
                    wait = min(wait, deadline - now)
            readable, _, _ = select.select([udp for udp, _ in bound], [], [], wait)
            for udp in readable:
                for device in _receive(udp, nonce):
                    with answered_lock:
                        answered.add(device.ip)
                    previous = devices.get(device.identity)
                    devices[device.identity] = device
                    if on_device and device != previous:
                        on_device(device)
    finally:
        if prober is not None:
            prober.stop()
        for udp, _ in bound:
            udp.close()

    # Legacy results are reported last, and only for hosts that never answered UDP, so a board
    # whose UDP reply arrived after its HTTP check is not listed twice.
    if prober is not None:
        for host, device in prober.collect():
            if device is not None:
                legacy_found[host] = device
    for host in sorted(legacy_found, key=_ip_sort_key):
        if host in answered:
            continue
        device = legacy_found[host]
        if device.identity in devices:
            continue
        devices[device.identity] = device
        if on_device:
            on_device(device)
    return sorted(devices.values(), key=lambda item: _ip_sort_key(item.ip))


def discover_devices(
    timeout: float = 3.2,
    on_device: Callable[[DiscoveredDevice], None] | None = None,
    cancelled: Callable[[], bool] | None = None,
    *,
    sweep: bool = True,
    plan: list[ScanInterface] | None = None,
) -> list[DiscoveredDevice]:
    """Find devices on the local networks.

    ``timeout`` is the minimum time discovery requests are sent and answers collected. With
    ``sweep`` the scan also finishes both unicast passes and the legacy HTTP check, which takes
    longer on large plans; estimate_scan_seconds() gives the typical total.
    """
    if not 0.5 <= timeout <= 30:
        raise ValueError("scan timeout must be between 0.5 and 30 seconds")
    if plan is None:
        plan = scan_plan(sweep=sweep)
    return _run_scan(plan, timeout, on_device, cancelled, legacy_port=LEGACY_HTTP_PORT if sweep else None)
