#!/usr/bin/env python3
"""Controlled BLE lab peripheral and live dashboard for the CMPE 453 demo.

Emulates a defensive IoT BLE peripheral on the local Linux BlueZ adapter while
serving a real-time browser dashboard on http://127.0.0.1:8765 to illustrate
unauthenticated GATT reads versus Just Works and LESC + MITM protection.

Usage:
  python3 ble_lab_peripheral.py --mode unsafe   # Open reads  -> OLED Grade F
  python3 ble_lab_peripheral.py --mode weak     # Just Works  -> OLED Grade C
  python3 ble_lab_peripheral.py --mode safe     # LESC + MITM -> OLED Grade A
"""

from __future__ import annotations

import argparse
from collections import deque
from collections.abc import Callable, Sequence
from dataclasses import dataclass
import datetime
import http.server
import json
import signal
import socketserver
import sys
import threading
from typing import Any
from urllib.parse import urlsplit

import dbus
import dbus.exceptions
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

try:
    from gi.repository import GLibUnix
except ImportError:  # Older PyGObject versions expose unix_signal_add on GLib only.
    GLibUnix = None

BLUEZ_SERVICE = "org.bluez"
ADAPTER_IFACE = "org.bluez.Adapter1"
GATT_MANAGER_IFACE = "org.bluez.GattManager1"
LE_ADV_MANAGER_IFACE = "org.bluez.LEAdvertisingManager1"
DBUS_OM_IFACE = "org.freedesktop.DBus.ObjectManager"
DBUS_PROP_IFACE = "org.freedesktop.DBus.Properties"
DBUS_INVALID_ARGS_ERR = "org.freedesktop.DBus.Error.InvalidArgs"
GATT_SERVICE_IFACE = "org.bluez.GattService1"
GATT_CHRC_IFACE = "org.bluez.GattCharacteristic1"
LE_ADV_IFACE = "org.bluez.LEAdvertisement1"

CUSTOM_SVC_UUID = "0000fff0-0000-1000-8000-00805f9b34fb"
CUSTOM_CHR_UUID = "0000fff1-0000-1000-8000-00805f9b34fb"
BATTERY_SVC_UUID = "0000180f-0000-1000-8000-00805f9b34fb"
BATTERY_CHR_UUID = "00002a19-0000-1000-8000-00805f9b34fb"

DEFAULT_HOST = "127.0.0.1"
DEFAULT_PORT = 8765
MAX_EVENT_LOG = 20
MAX_POST_BODY_BYTES = 4096


@dataclass(frozen=True)
class CharacteristicSpec:
    """Static definition of a simulated GATT characteristic."""

    uuid: str
    flags: tuple[str, ...]
    value: bytes
    label: str
    preview: str


@dataclass(frozen=True)
class ServiceSpec:
    """Static definition of a simulated GATT service."""

    uuid: str
    characteristics: tuple[CharacteristicSpec, ...]
    primary: bool = True


@dataclass(frozen=True)
class ModeConfig:
    """Advertised identity and GATT profile for one demo security posture."""

    local_name: str
    services: tuple[ServiceSpec, ...]


MODE_CONFIGS: dict[str, ModeConfig] = {
    "unsafe": ModeConfig(
        local_name="LAB-UNSAFE",
        services=(
            ServiceSpec(
                uuid=BATTERY_SVC_UUID,
                characteristics=(
                    CharacteristicSpec(
                        uuid=BATTERY_CHR_UUID,
                        flags=("read",),
                        value=bytes([77]),
                        label="Battery Level",
                        preview="77%",
                    ),
                ),
            ),
            ServiceSpec(
                uuid=CUSTOM_SVC_UUID,
                characteristics=(
                    CharacteristicSpec(
                        uuid=CUSTOM_CHR_UUID,
                        flags=("read",),
                        value=b"LOCK_STATUS:CLOSED",
                        label="Smart Lock Status",
                        preview="LOCK_STATUS:CLOSED",
                    ),
                ),
            ),
        ),
    ),
    "weak": ModeConfig(
        local_name="LAB-WEAK",
        services=(
            ServiceSpec(
                uuid=CUSTOM_SVC_UUID,
                characteristics=(
                    CharacteristicSpec(
                        uuid=CUSTOM_CHR_UUID,
                        flags=("encrypt-read",),
                        value=b"JUST_WORKS_NO_MITM",
                        label="Smart Lock Status",
                        preview="JUST_WORKS_NO_MITM",
                    ),
                ),
            ),
        ),
    ),
    "safe": ModeConfig(
        local_name="LAB-SAFE",
        services=(
            ServiceSpec(
                uuid=CUSTOM_SVC_UUID,
                characteristics=(
                    CharacteristicSpec(
                        uuid=CUSTOM_CHR_UUID,
                        flags=("encrypt-authenticated-read",),
                        value=b"PROTECTED_SECRET",
                        label="Smart Lock Status",
                        preview="PROTECTED_SECRET",
                    ),
                ),
            ),
        ),
    ),
}


class DashboardState:
    """Thread-safe audit state shared between the D-Bus loop and HTTP workers."""

    def __init__(
        self,
        mode: str = "unsafe",
        local_name: str = "LAB-UNSAFE",
        adapter_mac: str = "",
        max_events: int = MAX_EVENT_LOG,
    ) -> None:
        self._lock = threading.Lock()
        self._mode = mode
        self._local_name = local_name
        self._adapter_mac = adapter_mac
        self._exposed_reads = 0
        self._last_read_ts: str | None = None
        self._events: deque[dict[str, str]] = deque(maxlen=max_events)

    def set_adapter_mac(self, adapter_mac: str) -> None:
        with self._lock:
            self._adapter_mac = adapter_mac

    def record_event(
        self,
        service_label: str,
        uuid: str,
        flags: Sequence[str],
        preview: str,
    ) -> None:
        ts = datetime.datetime.now().strftime("%H:%M:%S")
        entry = {
            "time": ts,
            "service": service_label,
            "uuid": uuid,
            "flags": ", ".join(flags),
            "leaked_sample": preview,
        }
        with self._lock:
            self._exposed_reads += 1
            self._last_read_ts = ts
            self._events.appendleft(entry)

    def clear(self) -> None:
        with self._lock:
            self._exposed_reads = 0
            self._last_read_ts = None
            self._events.clear()

    def snapshot(self) -> dict[str, Any]:
        with self._lock:
            return {
                "mode": self._mode,
                "local_name": self._local_name,
                "adapter_mac": self._adapter_mac,
                "exposed_reads": self._exposed_reads,
                "last_read_ts": self._last_read_ts,
                "events": list(self._events),
            }

    def to_json_bytes(self) -> bytes:
        return json.dumps(self.snapshot()).encode("utf-8")


HTML_PAGE = """<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width,initial-scale=1" />
<title>CMPE 453 — Simulated BLE IoT Target</title>
<style>
  :root {
    --bg: #0b1020; --card: #131a2e; --border: #253050; --text: #eef2ff; --muted: #94a3b8;
    --red: #ef4444; --amber: #f59e0b; --green: #22c55e; --blue: #38bdf8;
  }
  * { box-sizing: border-box; font-family: system-ui, -apple-system, sans-serif; }
  body { margin: 0; background: var(--bg); color: var(--text); padding: 28px; }
  .wrap { max-width: 920px; margin: 0 auto; }
  .top { display: flex; justify-content: space-between; align-items: center; gap: 16px; flex-wrap: wrap; }
  h1 { margin: 0; font-size: 1.65rem; letter-spacing: -0.02em; }
  .sub { color: var(--muted); margin-top: 4px; font-size: 0.95rem; }
  .pill { padding: 8px 16px; border-radius: 999px; font-weight: 700; font-size: 0.9rem; letter-spacing: 0.04em; }
  .pill.unsafe { background: rgba(239,68,68,.18); color: #fca5a5; border: 1px solid var(--red); }
  .pill.weak   { background: rgba(245,158,11,.18); color: #fcd34d; border: 1px solid var(--amber); }
  .pill.safe   { background: rgba(34,197,94,.18); color: #86efac; border: 1px solid var(--green); }

  .banner {
    margin-top: 22px; padding: 24px 26px; border-radius: 16px;
    border: 2px solid var(--border); background: var(--card);
    transition: all 0.25s ease;
  }
  .banner.alert {
    border-color: var(--red); background: rgba(239,68,68,0.16);
    box-shadow: 0 0 36px rgba(239,68,68,0.28);
  }
  .banner.weak-alert {
    border-color: var(--amber); background: rgba(245,158,11,0.15);
  }
  .banner.safe-ok {
    border-color: var(--green); background: rgba(34,197,94,0.12);
  }
  .banner-title { font-size: 1.5rem; font-weight: 800; margin: 0 0 8px 0; }
  .banner-desc { margin: 0; color: #dbeafe; font-size: 1.02rem; line-height: 1.45; }

  .grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(200px, 1fr)); gap: 14px; margin-top: 20px; }
  .metric { background: var(--card); border: 1px solid var(--border); border-radius: 14px; padding: 16px 18px; }
  .metric .k { color: var(--muted); font-size: 0.82rem; text-transform: uppercase; letter-spacing: 0.06em; }
  .metric .v { font-size: 1.4rem; font-weight: 700; margin-top: 6px; }

  .log-card { margin-top: 22px; background: var(--card); border: 1px solid var(--border); border-radius: 14px; padding: 18px 20px; }
  .log-head { display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px; }
  .log-head h2 { margin: 0; font-size: 1.05rem; }
  button {
    background: #1e293b; color: var(--text); border: 1px solid var(--border);
    padding: 6px 12px; border-radius: 8px; cursor: pointer; font-weight: 600;
  }
  button:hover:not(:disabled) { background: #334155; }
  button:disabled { opacity: 0.6; cursor: wait; }
  table { width: 100%; border-collapse: collapse; font-size: 0.92rem; }
  th, td { text-align: left; padding: 9px 10px; border-bottom: 1px solid #1e293b; }
  th { color: var(--muted); font-weight: 600; font-size: 0.8rem; text-transform: uppercase; }
  td.empty { color: #64748b; }
  code { background: #0f172a; padding: 2px 6px; border-radius: 5px; color: var(--blue); }
</style>
</head>
<body>
<div class="wrap">
  <div class="top">
    <div>
      <h1>Simulated Smart IoT BLE Device</h1>
      <div class="sub">CMPE 453 Live Audit Target &mdash; Smart Lock &amp; Battery Sensor (<code id="mac">...</code>)</div>
    </div>
    <div id="pill" class="pill unsafe">LOADING...</div>
  </div>

  <div id="banner" class="banner">
    <div id="btitle" class="banner-title">Waiting for BLE Audit Kit...</div>
    <p id="bdesc" class="banner-desc">Select this device with ESP32 BOOT and hold STM32 PA0 for 2 s.</p>
  </div>

  <div class="grid">
    <div class="metric"><div class="k">BLE Advertised Name</div><div class="v" id="devname">-</div></div>
    <div class="metric"><div class="k">Simulated Battery</div><div class="v" id="batt">77% (0x2A19)</div></div>
    <div class="metric"><div class="k">Simulated Lock State</div><div class="v" id="lockstate">LOCKED</div></div>
    <div class="metric"><div class="k">Unauthorized Reads</div><div class="v" id="rcount">0</div></div>
  </div>

  <div class="log-card">
    <div class="log-head">
      <h2>Live GATT Access Log</h2>
      <button type="button" id="clear-btn">Clear Log</button>
    </div>
    <table>
      <thead><tr><th>Time</th><th>Exposed Service</th><th>GATT Flags</th><th>Leaked Field</th></tr></thead>
      <tbody id="tbody"><tr><td colspan="4" class="empty">No GATT reads received yet.</td></tr></tbody>
    </table>
  </div>
</div>

<script>
const VALID_MODES = new Set(['unsafe', 'weak', 'safe']);
let stateVersion = 0;
let activePolls = 0;

function shortUuid(uuid) {
  if (typeof uuid !== 'string') return '';
  const match = /^0000([0-9a-fA-F]{4})-0000-1000-8000-00805f9b34fb$/.exec(uuid);
  return match ? match[1].toUpperCase() : uuid.toUpperCase();
}

function makeCodeCell(text) {
  const td = document.createElement('td');
  const code = document.createElement('code');
  code.textContent = text == null ? '' : String(text);
  td.appendChild(code);
  return td;
}

function renderEvents(tbody, events) {
  if (!Array.isArray(events) || events.length === 0) {
    const tr = document.createElement('tr');
    const td = document.createElement('td');
    td.colSpan = 4;
    td.className = 'empty';
    td.textContent = 'No unauthorized GATT reads recorded.';
    tr.appendChild(td);
    tbody.replaceChildren(tr);
    return;
  }

  const rows = events.map((ev) => {
    const tr = document.createElement('tr');

    const timeTd = document.createElement('td');
    timeTd.textContent = ev.time == null ? '' : String(ev.time);
    tr.appendChild(timeTd);

    const svcTd = document.createElement('td');
    const svcBold = document.createElement('b');
    svcBold.textContent = ev.service == null ? '' : String(ev.service);
    const uuidCode = document.createElement('code');
    uuidCode.textContent = shortUuid(ev.uuid);
    svcTd.appendChild(svcBold);
    svcTd.appendChild(document.createTextNode(' '));
    svcTd.appendChild(uuidCode);
    tr.appendChild(svcTd);

    tr.appendChild(makeCodeCell(ev.flags));
    tr.appendChild(makeCodeCell(ev.leaked_sample));
    return tr;
  });

  tbody.replaceChildren(...rows);
}

function renderState(s) {
  const mode = VALID_MODES.has(s.mode) ? s.mode : 'unsafe';
  const reads = Number(s.exposed_reads) || 0;
  const lastTs = s.last_read_ts || '-';

  document.getElementById('mac').textContent = s.adapter_mac || 'hci0';
  document.getElementById('devname').textContent = s.local_name || '-';
  document.getElementById('rcount').textContent = String(reads);
  document.getElementById('batt').textContent = mode === 'unsafe' ? '77% (0x2A19)' : 'Not Exposed';

  const pill = document.getElementById('pill');
  const banner = document.getElementById('banner');
  const btitle = document.getElementById('btitle');
  const bdesc = document.getElementById('bdesc');
  const lock = document.getElementById('lockstate');

  pill.className = 'pill ' + mode;

  if (mode === 'unsafe') {
    pill.textContent = 'POSTURE: UNSAFE (OPEN GATT)';
    if (reads > 0) {
      banner.className = 'banner alert';
      btitle.textContent = 'UNAUTHENTICATED BLE DATA LEAK DETECTED!';
      bdesc.textContent =
        'An unpaired BLE device just read private IoT telemetry (' + reads +
        ' reads, last at ' + lastTs + ') with ZERO PIN/encryption. OLED reports GRADE F - EXPOSED.';
      lock.textContent = 'STATE EXPOSED!';
      lock.style.color = '#ef4444';
    } else {
      banner.className = 'banner';
      btitle.textContent = 'Vulnerable IoT Peripheral Ready (No Auth)';
      bdesc.textContent =
        'Hold STM32 PA0 for 2 s to audit this peripheral. Because GATT read requires no encryption, ' +
        'the kit will expose the misconfiguration.';
      lock.textContent = 'LOCKED (Unprotected)';
      lock.style.color = '#f59e0b';
    }
  } else if (mode === 'weak') {
    pill.textContent = 'POSTURE: WEAK (JUST WORKS)';
    banner.className = reads > 0 ? 'banner weak-alert' : 'banner';
    btitle.textContent = reads > 0
      ? 'WEAK JUST-WORKS PAIRING EXPOSED!'
      : 'Just-Works Peripheral Ready (No MITM)';
    bdesc.textContent = reads > 0
      ? 'Link encrypted without passkey/MITM authentication (' + reads + ' reads, last at ' + lastTs +
        '). OLED reports GRADE C - WEAK ENC.'
      : 'Link encrypted without passkey/MITM authentication. OLED reports GRADE C - WEAK ENC.';
    lock.textContent = 'LOCKED (No MITM)';
    lock.style.color = '#f59e0b';
  } else {
    pill.textContent = 'POSTURE: SAFE (LESC + MITM)';
    banner.className = 'banner safe-ok';
    btitle.textContent = 'PROTECTED — LESC + MITM Authentication Enforced';
    bdesc.textContent = reads === 0
      ? 'Unauthenticated BLE read attempts are rejected at the BLE stack before reaching application data (0 leaked reads). OLED reports GRADE A - SAFE.'
      : 'LESC + MITM authentication enforced (' + reads + ' authenticated reads, last at ' + lastTs + '). OLED reports GRADE A - SAFE.';
    lock.textContent = 'LOCKED (Protected)';
    lock.style.color = '#22c55e';
  }

  renderEvents(document.getElementById('tbody'), s.events);
}

async function poll(force = false) {
  if (activePolls > 0 && !force) return;
  activePolls += 1;
  const seq = ++stateVersion;
  try {
    const resp = await fetch('/api/state', { cache: 'no-store' });
    if (!resp.ok) return;
    const data = await resp.json();
    if (seq === stateVersion) {
      renderState(data);
    }
  } catch (_err) {
    // Keep last rendered state while the local server is restarting.
  } finally {
    activePolls -= 1;
  }
}

async function clearLog() {
  const btn = document.getElementById('clear-btn');
  btn.disabled = true;
  stateVersion += 1;
  try {
    const resp = await fetch('/api/clear', { method: 'POST', cache: 'no-store' });
    if (resp.ok) {
      await poll(true);
    }
  } catch (_err) {
    // Next periodic poll will resynchronize state.
  } finally {
    btn.disabled = false;
  }
}

document.getElementById('clear-btn').addEventListener('click', clearLog);
poll();
setInterval(() => poll(false), 400);
</script>
</body>
</html>
"""


class ThreadingDashboardServer(socketserver.ThreadingTCPServer):
    """Multi-threaded HTTP server so stalled browser sockets never block polling or shutdown."""

    allow_reuse_address = True
    daemon_threads = True
    block_on_close = False

    def __init__(
        self,
        server_address: tuple[str, int],
        handler_cls: type[http.server.BaseHTTPRequestHandler],
        state: DashboardState,
    ) -> None:
        self.state = state
        super().__init__(server_address, handler_cls)


class DashboardHandler(http.server.BaseHTTPRequestHandler):
    """HTTP handler serving the static dashboard and JSON audit state."""

    server: ThreadingDashboardServer

    def log_message(self, format: str, *args: Any) -> None:
        return

    def _send_response(
        self,
        status: int,
        body: bytes,
        content_type: str | None = None,
        *,
        no_store: bool = False,
    ) -> None:
        self.send_response(status)
        if content_type is not None:
            self.send_header("Content-Type", content_type)
        if no_store:
            self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.close_connection = True
        self.end_headers()
        if body:
            try:
                self.wfile.write(body)
            except (BrokenPipeError, ConnectionResetError):
                pass

    def _drain_request_body(self) -> None:
        raw_len = self.headers.get("Content-Length")
        if not raw_len:
            return
        try:
            length = int(raw_len)
        except ValueError:
            return
        if 0 < length <= MAX_POST_BODY_BYTES:
            try:
                self.rfile.read(length)
            except (BrokenPipeError, ConnectionResetError):
                pass

    def do_GET(self) -> None:
        path = urlsplit(self.path).path
        if path == "/api/state":
            self._send_response(
                200,
                self.server.state.to_json_bytes(),
                "application/json; charset=utf-8",
                no_store=True,
            )
        elif path in ("/", "/index.html"):
            self._send_response(
                200,
                HTML_PAGE.encode("utf-8"),
                "text/html; charset=utf-8",
                no_store=True,
            )
        elif path == "/favicon.ico":
            self._send_response(204, b"")
        else:
            self._send_response(404, b"Not Found\n", "text/plain; charset=utf-8")

    def do_POST(self) -> None:
        path = urlsplit(self.path).path
        self._drain_request_body()
        if path == "/api/clear":
            self.server.state.clear()
            self._send_response(
                200,
                b'{"ok": true}',
                "application/json; charset=utf-8",
                no_store=True,
            )
        else:
            self._send_response(404, b"Not Found\n", "text/plain; charset=utf-8")


def _invalid_interface_error(interface: str) -> dbus.exceptions.DBusException:
    return dbus.exceptions.DBusException(
        f"Invalid interface: {interface}",
        name=DBUS_INVALID_ARGS_ERR,
    )


class Advertisement(dbus.service.Object):
    """BlueZ LEAdvertisement1 object exposing the simulated target's local name."""

    def __init__(
        self,
        bus: dbus.Bus,
        index: int,
        local_name: str,
        on_release: Callable[[], None] | None = None,
    ) -> None:
        self.path = f"/org/cmpe453/adv{index}"
        self.local_name = local_name
        self._on_release = on_release
        super().__init__(bus, self.path)

    def get_properties(self) -> dict[str, dict[str, Any]]:
        return {
            LE_ADV_IFACE: {
                "Type": dbus.String("peripheral"),
                "LocalName": dbus.String(self.local_name),
                "Discoverable": dbus.Boolean(True),
            }
        }

    @dbus.service.method(DBUS_PROP_IFACE, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface: str) -> dict[str, Any]:
        if interface != LE_ADV_IFACE:
            raise _invalid_interface_error(interface)
        return self.get_properties()[LE_ADV_IFACE]

    @dbus.service.method(LE_ADV_IFACE, in_signature="", out_signature="")
    def Release(self) -> None:
        print("[ADV] Released by BlueZ")
        if self._on_release is not None:
            self._on_release()


class Characteristic(dbus.service.Object):
    """BlueZ GattCharacteristic1 object recording read accesses to DashboardState."""

    def __init__(
        self,
        bus: dbus.Bus,
        path: str,
        service_path: str,
        spec: CharacteristicSpec,
        state: DashboardState,
    ) -> None:
        self.path = path
        self.service_path = service_path
        self.spec = spec
        self.value = [dbus.Byte(b) for b in spec.value]
        self._state = state
        super().__init__(bus, self.path)

    def get_properties(self) -> dict[str, dict[str, Any]]:
        return {
            GATT_CHRC_IFACE: {
                "Service": dbus.ObjectPath(self.service_path),
                "UUID": dbus.String(self.spec.uuid),
                "Flags": dbus.Array(list(self.spec.flags), signature="s"),
            }
        }

    @dbus.service.method(DBUS_PROP_IFACE, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface: str) -> dict[str, Any]:
        if interface != GATT_CHRC_IFACE:
            raise _invalid_interface_error(interface)
        return self.get_properties()[GATT_CHRC_IFACE]

    @dbus.service.method(GATT_CHRC_IFACE, in_signature="a{sv}", out_signature="ay")
    def ReadValue(self, options: dict[str, Any]) -> dbus.Array:
        try:
            offset = max(0, int(options.get("offset", 0)))
        except (TypeError, ValueError):
            offset = 0

        if offset == 0:
            print(
                f"[GATT] ReadValue on {self.spec.label} "
                f"({self.spec.uuid}, flags={list(self.spec.flags)})"
            )
            self._state.record_event(
                self.spec.label,
                self.spec.uuid,
                self.spec.flags,
                self.spec.preview,
            )
        return dbus.Array(self.value[offset:], signature="y")


class Service(dbus.service.Object):
    """BlueZ GattService1 container holding one or more characteristics."""

    def __init__(self, bus: dbus.Bus, path: str, uuid: str, primary: bool = True) -> None:
        self.path = path
        self.uuid = uuid
        self.primary = primary
        self.characteristics: list[Characteristic] = []
        super().__init__(bus, self.path)

    def add_characteristic(self, chrc: Characteristic) -> None:
        self.characteristics.append(chrc)

    def get_properties(self) -> dict[str, dict[str, Any]]:
        return {
            GATT_SERVICE_IFACE: {
                "UUID": dbus.String(self.uuid),
                "Primary": dbus.Boolean(self.primary),
                "Characteristics": dbus.Array(
                    [dbus.ObjectPath(c.path) for c in self.characteristics],
                    signature="o",
                ),
            }
        }

    @dbus.service.method(DBUS_PROP_IFACE, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface: str) -> dict[str, Any]:
        if interface != GATT_SERVICE_IFACE:
            raise _invalid_interface_error(interface)
        return self.get_properties()[GATT_SERVICE_IFACE]


class GattApplication(dbus.service.Object):
    """BlueZ ObjectManager root exporting the mode-specific GATT hierarchy."""

    def __init__(self, bus: dbus.Bus, mode: str, state: DashboardState) -> None:
        self.path = "/org/cmpe453/app"
        self.services: list[Service] = []
        super().__init__(bus, self.path)

        config = MODE_CONFIGS[mode]
        for svc_idx, svc_spec in enumerate(config.services):
            svc_path = f"{self.path}/svc{svc_idx}"
            svc = Service(bus, svc_path, svc_spec.uuid, primary=svc_spec.primary)
            for chr_idx, chr_spec in enumerate(svc_spec.characteristics):
                chr_path = f"{svc_path}/chr{chr_idx}"
                svc.add_characteristic(Characteristic(bus, chr_path, svc_path, chr_spec, state))
            self.services.append(svc)

    @dbus.service.method(DBUS_OM_IFACE, out_signature="a{oa{sa{sv}}}")
    def GetManagedObjects(self) -> dict[dbus.ObjectPath, dict[str, dict[str, Any]]]:
        response: dict[dbus.ObjectPath, dict[str, dict[str, Any]]] = {}
        for svc in self.services:
            response[dbus.ObjectPath(svc.path)] = svc.get_properties()
            for chrc in svc.characteristics:
                response[dbus.ObjectPath(chrc.path)] = chrc.get_properties()
        return response


def find_adapter(
    bus: dbus.Bus,
    preferred: str | None = None,
) -> tuple[str | None, str]:
    """Return `(object_path, mac_address)` for a GATT + LE Advertising adapter."""
    om = dbus.Interface(bus.get_object(BLUEZ_SERVICE, "/"), DBUS_OM_IFACE)
    managed = om.GetManagedObjects()
    for path in sorted(managed):
        ifaces = managed[path]
        if GATT_MANAGER_IFACE not in ifaces or LE_ADV_MANAGER_IFACE not in ifaces:
            continue
        path_str = str(path)
        if preferred and path_str != preferred and not path_str.endswith(f"/{preferred}"):
            continue
        mac = str(ifaces.get(ADAPTER_IFACE, {}).get("Address", ""))
        return path_str, mac
    return None, ""


def configure_adapter(bus: dbus.Bus, adapter_path: str) -> None:
    """Power on the BlueZ adapter and enable discoverability when permitted."""
    adapter_props = dbus.Interface(
        bus.get_object(BLUEZ_SERVICE, adapter_path),
        DBUS_PROP_IFACE,
    )
    try:
        adapter_props.Set(ADAPTER_IFACE, "Powered", dbus.Boolean(True))
    except dbus.exceptions.DBusException as exc:
        raise RuntimeError(
            f"Failed to power on {adapter_path}: {exc}. "
            "Check bluetooth.service, rfkill status, and D-Bus permissions."
        ) from exc

    for prop_name, value in (
        ("DiscoverableTimeout", dbus.UInt32(0)),
        ("Discoverable", dbus.Boolean(True)),
    ):
        try:
            adapter_props.Set(ADAPTER_IFACE, prop_name, value)
        except dbus.exceptions.DBusException as exc:
            print(
                f"[WARN] Could not set {ADAPTER_IFACE}.{prop_name} on {adapter_path}: {exc}",
                file=sys.stderr,
            )


def install_unix_signal_handler(signum: int, callback: Callable[..., bool]) -> None:
    """Register a main-loop-safe POSIX signal callback on GLib."""
    if GLibUnix is not None and hasattr(GLibUnix, "signal_add"):
        GLibUnix.signal_add(GLib.PRIORITY_HIGH, signum, callback)
    else:
        GLib.unix_signal_add(GLib.PRIORITY_HIGH, signum, callback)


def parse_port(raw: str) -> int:
    """Validate TCP port argument in the range 1..65535."""
    try:
        port = int(raw)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"invalid port: {raw!r}") from exc
    if not 1 <= port <= 65535:
        raise argparse.ArgumentTypeError(f"port must be between 1 and 65535, got {port}")
    return port


def parse_args(argv: Sequence[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="CMPE 453 Simulated BLE IoT Target + Live UI"
    )
    parser.add_argument(
        "--mode",
        choices=tuple(MODE_CONFIGS),
        default="unsafe",
        help="Security posture to emulate (default: unsafe).",
    )
    parser.add_argument(
        "--port",
        type=parse_port,
        default=DEFAULT_PORT,
        help=f"Loopback HTTP dashboard port (default: {DEFAULT_PORT}).",
    )
    parser.add_argument(
        "--adapter",
        default=None,
        help="Optional BlueZ adapter name or D-Bus path (e.g. hci0).",
    )
    return parser.parse_args(argv)


def main(argv: Sequence[str] | None = None) -> int:
    args = parse_args(argv)
    config = MODE_CONFIGS[args.mode]
    state = DashboardState(mode=args.mode, local_name=config.local_name)

    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    try:
        bus = dbus.SystemBus()
        adapter_path, adapter_mac = find_adapter(bus, preferred=args.adapter)
    except dbus.exceptions.DBusException as exc:
        print(
            f"ERROR: Could not query BlueZ over D-Bus: {exc}. Is bluetooth.service running?",
            file=sys.stderr,
        )
        return 1

    if not adapter_path:
        target = f" matching '{args.adapter}'" if args.adapter else ""
        print(
            f"ERROR: No BlueZ GATT/LE Advertising adapter found{target}.",
            file=sys.stderr,
        )
        return 1

    state.set_adapter_mac(adapter_mac)

    try:
        httpd = ThreadingDashboardServer((DEFAULT_HOST, args.port), DashboardHandler, state)
    except OSError as exc:
        print(
            f"ERROR: Could not bind dashboard server on {DEFAULT_HOST}:{args.port}: {exc}",
            file=sys.stderr,
        )
        return 1

    http_thread: threading.Thread | None = None
    gatt_registered = False
    adv_registered = False
    exit_code = 0
    gatt_mgr = None
    adv_mgr = None
    app = None
    adv = None

    try:
        try:
            configure_adapter(bus, adapter_path)
        except RuntimeError as exc:
            print(f"ERROR: {exc}", file=sys.stderr)
            return 1

        gatt_mgr = dbus.Interface(bus.get_object(BLUEZ_SERVICE, adapter_path), GATT_MANAGER_IFACE)
        adv_mgr = dbus.Interface(bus.get_object(BLUEZ_SERVICE, adapter_path), LE_ADV_MANAGER_IFACE)

        def on_adv_released() -> None:
            nonlocal adv_registered
            adv_registered = False

        app = GattApplication(bus, args.mode, state)
        adv = Advertisement(bus, 0, config.local_name, on_release=on_adv_released)

        http_thread = threading.Thread(target=httpd.serve_forever, daemon=True)
        http_thread.start()
        bound_port = httpd.server_address[1]
        print(f"[UI] Live IoT Target Dashboard: http://{DEFAULT_HOST}:{bound_port}")

        loop = GLib.MainLoop()

        def on_gatt_ok() -> None:
            nonlocal gatt_registered
            gatt_registered = True
            print(f"[GATT] Application registered ({args.mode})")

        def on_gatt_err(err: Any) -> None:
            nonlocal exit_code
            exit_code = 1
            print(f"[GATT] Register failed: {err}", file=sys.stderr)
            loop.quit()

        def on_adv_ok() -> None:
            nonlocal adv_registered
            adv_registered = True
            print(f"[ADV] Advertising '{config.local_name}' on {adapter_path} ({adapter_mac})")

        def on_adv_err(err: Any) -> None:
            nonlocal exit_code
            exit_code = 1
            print(f"[ADV] Register failed: {err}", file=sys.stderr)
            loop.quit()

        def on_shutdown_signal(*_args: Any) -> bool:
            loop.quit()
            return GLib.SOURCE_REMOVE

        install_unix_signal_handler(signal.SIGINT, on_shutdown_signal)
        install_unix_signal_handler(signal.SIGTERM, on_shutdown_signal)

        try:
            gatt_mgr.RegisterApplication(
                app.path,
                {},
                reply_handler=on_gatt_ok,
                error_handler=on_gatt_err,
            )
            adv_mgr.RegisterAdvertisement(
                adv.path,
                {},
                reply_handler=on_adv_ok,
                error_handler=on_adv_err,
            )
        except dbus.exceptions.DBusException as exc:
            print(f"ERROR: Failed to initiate BlueZ registration: {exc}", file=sys.stderr)
            return 1

        loop.run()
    finally:
        if adv_registered and adv_mgr is not None and adv is not None:
            try:
                adv_mgr.UnregisterAdvertisement(adv.path)
            except dbus.exceptions.DBusException as exc:
                print(f"[WARN] UnregisterAdvertisement failed: {exc}", file=sys.stderr)
        if gatt_registered and gatt_mgr is not None and app is not None:
            try:
                gatt_mgr.UnregisterApplication(app.path)
            except dbus.exceptions.DBusException as exc:
                print(f"[WARN] UnregisterApplication failed: {exc}", file=sys.stderr)
        if http_thread is not None:
            httpd.shutdown()
            http_thread.join(timeout=1.0)
        httpd.server_close()

    return exit_code


if __name__ == "__main__":
    sys.exit(main())
