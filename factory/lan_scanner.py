#!/usr/bin/env python3
"""Desktop LAN scanner for SMS Forwarder devices."""

from __future__ import annotations

import argparse
import json
import queue
import sys
import threading
import webbrowser
from typing import Iterable

try:
    from .lan_discovery import (
        DiscoveredDevice,
        ScanInterface,
        discover_devices,
        estimate_scan_seconds,
        local_ipv4_addresses,
        scan_plan,
        swept_networks,
    )
except ImportError:
    from lan_discovery import (
        DiscoveredDevice,
        ScanInterface,
        discover_devices,
        estimate_scan_seconds,
        local_ipv4_addresses,
        scan_plan,
        swept_networks,
    )


APP_NAME = "SMS Forwarder 局域网发现工具"
SCAN_TIMEOUT = 3.5


def phone_label(device: DiscoveredDevice) -> str:
    """Text for the phone-number column."""
    if device.legacy:
        return "未知"
    if device.phone is None:
        return "需升级固件"  # firmware up to v1.7.1 does not report it
    if not device.phone:
        return "热点模式不显示" if device.ap_mode else "未设置"
    return device.phone + ("（手动）" if device.phone_source == "manual" else "")


class ScannerApp:
    def __init__(self, root, sweep: bool = True) -> None:
        import tkinter as tk
        from tkinter import messagebox, ttk

        self.root = root
        self.sweep = sweep
        self.tk = tk
        self.ttk = ttk
        self.messagebox = messagebox
        self.events: queue.Queue[tuple[str, object]] = queue.Queue()
        self.devices: dict[str, DiscoveredDevice] = {}
        self.rows: dict[str, str] = {}
        self.scanning = False
        self.cancel_event = threading.Event()

        root.title(APP_NAME)
        root.geometry("1240x610")
        root.minsize(960, 440)
        try:
            root.tk.call("tk", "scaling", max(1.0, root.winfo_fpixels("1i") / 96.0))
        except Exception:
            pass

        style = ttk.Style(root)
        if "vista" in style.theme_names():
            style.theme_use("vista")
        style.configure("Title.TLabel", font=("Microsoft YaHei UI", 19, "bold"))
        style.configure("Hint.TLabel", foreground="#5f6470")

        frame = ttk.Frame(root, padding=18)
        frame.pack(fill="both", expand=True)
        ttk.Label(frame, text="SMS Forwarder 设备发现", style="Title.TLabel").pack(anchor="w")
        intro = (
            "逐个探测本机所在网段的每个地址，查找 SMS Forwarder 设备。"
            if sweep
            else "只发送广播查找 SMS Forwarder 设备（已关闭逐个探测）。"
        )
        ttk.Label(
            frame,
            text=intro + "会显示设备上报的本机号码；不会读取 ICCID、短信、Wi-Fi 密码或通知密钥。",
            style="Hint.TLabel",
        ).pack(anchor="w", pady=(3, 14))

        toolbar = ttk.Frame(frame)
        toolbar.pack(fill="x", pady=(0, 10))
        self.scan_button = ttk.Button(toolbar, text="扫描局域网", command=self.start_scan)
        self.scan_button.pack(side="left")
        self.open_button = ttk.Button(toolbar, text="打开管理页面", command=self.open_selected, state="disabled")
        self.open_button.pack(side="left", padx=8)
        self.copy_button = ttk.Button(toolbar, text="复制 IP", command=self.copy_selected, state="disabled")
        self.copy_button.pack(side="left")
        self.status_var = tk.StringVar(value="准备扫描")
        ttk.Label(toolbar, textvariable=self.status_var, style="Hint.TLabel").pack(side="right")

        columns = ("ip", "phone", "firmware", "modem", "ota", "mode", "mac", "chip")
        self.tree = ttk.Treeview(frame, columns=columns, show="headings", selectmode="browse", height=15)
        settings = (
            ("ip", "IP 地址", 135),
            ("phone", "手机号", 170),
            ("firmware", "固件版本", 150),
            ("modem", "蜂窝模组", 105),
            ("ota", "在线 OTA", 90),
            ("mode", "网络模式", 100),
            ("mac", "Wi-Fi MAC", 155),
            ("chip", "设备 ID", 140),
        )
        for key, title, width in settings:
            self.tree.heading(key, text=title)
            self.tree.column(key, width=width, minwidth=70, anchor="w")
        scroll = ttk.Scrollbar(frame, orient="vertical", command=self.tree.yview)
        self.tree.configure(yscrollcommand=scroll.set)
        self.tree.pack(side="left", fill="both", expand=True)
        scroll.pack(side="right", fill="y")
        self.tree.bind("<<TreeviewSelect>>", self.selection_changed)
        self.tree.bind("<Double-1>", lambda _event: self.open_selected())

        footer = ttk.Frame(root, padding=(18, 0, 18, 14))
        footer.pack(fill="x")
        self.adapters_var = tk.StringVar()
        ttk.Label(footer, textvariable=self.adapters_var, style="Hint.TLabel").pack(anchor="w")
        self.update_adapters()
        root.after(100, self.poll_events)
        root.after(350, self.start_scan)

    def update_adapters(self) -> list[ScanInterface]:
        addresses = local_ipv4_addresses()
        plan = scan_plan(addresses, sweep=self.sweep)
        networks = swept_networks(plan)
        text = "本机 IPv4：" + ("、".join(addresses) if addresses else "未检测到")
        if networks:
            text += "    扫描网段：" + "、".join(networks)
        elif not self.sweep:
            text += "    已关闭逐个探测（--no-sweep），仅发送广播"
        else:
            text += "    没有可逐个探测的私有网段，仅发送广播"
        self.adapters_var.set(text)
        return plan

    def start_scan(self) -> None:
        if self.scanning:
            return
        self.scanning = True
        self.cancel_event.clear()
        # Start from an empty list: the same board can be keyed by IP in one scan (old firmware,
        # found over HTTP) and by chip ID in the next (after an upgrade).
        self.tree.delete(*self.tree.get_children())
        self.rows.clear()
        self.devices.clear()
        self.selection_changed()
        self.scan_button.configure(state="disabled", text="正在扫描…")
        plan = self.update_adapters()
        networks = swept_networks(plan)
        seconds = estimate_scan_seconds(plan, SCAN_TIMEOUT, legacy=self.sweep)
        self.status_var.set(
            f"正在逐个探测 {'、'.join(networks)}，约需 {seconds} 秒"
            if networks
            else f"正在广播发现请求，约需 {seconds} 秒"
        )

        def worker() -> None:
            try:
                result = discover_devices(
                    timeout=SCAN_TIMEOUT,
                    sweep=self.sweep,
                    plan=plan,
                    on_device=lambda device: self.events.put(("device", device)),
                    cancelled=self.cancel_event.is_set,
                )
                self.events.put(("done", result))
            except Exception as exc:
                self.events.put(("error", str(exc)))

        threading.Thread(target=worker, daemon=True).start()

    def add_device(self, device: DiscoveredDevice) -> None:
        self.devices[device.identity] = device
        if device.legacy:
            # Recognised over HTTP only: firmware before v1.6.0 does not report these details.
            values = (device.ip, phone_label(device), "v1.6.0 之前（未知）", "未知", "未知", "未知", "—", "—")
        else:
            values = (
                device.ip,
                phone_label(device),
                device.firmware,
                device.modem,
                "支持" if device.ota else "不支持",
                "配置热点" if device.ap_mode else "局域网",
                device.mac,
                device.chip_id,
            )
        if device.identity in self.rows:
            self.tree.item(self.rows[device.identity], values=values)
        else:
            row = self.tree.insert("", "end", values=values)
            self.rows[device.identity] = row
            if len(self.rows) == 1:
                self.tree.selection_set(row)
        self.status_var.set(f"已发现 {len(self.devices)} 台设备，继续扫描…")

    def selected_device(self) -> DiscoveredDevice | None:
        selection = self.tree.selection()
        if not selection:
            return None
        row = selection[0]
        for identity, item in self.rows.items():
            if item == row:
                return self.devices.get(identity)
        return None

    def selection_changed(self, _event=None) -> None:
        state = "normal" if self.selected_device() else "disabled"
        self.open_button.configure(state=state)
        self.copy_button.configure(state=state)

    def open_selected(self) -> None:
        device = self.selected_device()
        if device:
            webbrowser.open(device.url)

    def copy_selected(self) -> None:
        device = self.selected_device()
        if not device:
            return
        self.root.clipboard_clear()
        self.root.clipboard_append(device.ip)
        self.status_var.set(f"已复制 {device.ip}")

    def poll_events(self) -> None:
        try:
            while True:
                kind, value = self.events.get_nowait()
                if kind == "device":
                    self.add_device(value)
                elif kind == "done":
                    self.scanning = False
                    self.scan_button.configure(state="normal", text="重新扫描")
                    count = len(value)
                    legacy = sum(1 for item in value if item.legacy)
                    if not count:
                        message = "未发现设备；请确认设备已通电、与电脑连在同一网段，且路由器未启用 AP 隔离"
                    elif legacy:
                        message = f"扫描完成，共发现 {count} 台设备，其中 {legacy} 台为旧固件，建议升级"
                    else:
                        message = f"扫描完成，共发现 {count} 台设备"
                    self.status_var.set(message)
                elif kind == "error":
                    self.scanning = False
                    self.scan_button.configure(state="normal", text="重新扫描")
                    self.status_var.set("扫描失败")
                    self.messagebox.showerror(APP_NAME, str(value))
        except queue.Empty:
            pass
        self.root.after(100, self.poll_events)


def parse_args(argv: Iterable[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=APP_NAME)
    parser.add_argument("--json", action="store_true", help="扫描后输出 JSON，不打开窗口")
    parser.add_argument(
        "--timeout",
        type=float,
        default=SCAN_TIMEOUT,
        help="发现请求至少发送和等待的秒数，范围 0.5-30；逐个探测和旧固件识别完成前不会提前结束",
    )
    parser.add_argument(
        "--no-sweep",
        action="store_true",
        help="只发送广播，不逐个探测同网段地址，也不识别旧固件",
    )
    return parser.parse_args(argv)


def main(argv: Iterable[str] | None = None) -> int:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    args = parse_args(argv)
    if args.json:
        devices = discover_devices(args.timeout, sweep=not args.no_sweep)
        print(json.dumps([item.to_dict() for item in devices], ensure_ascii=False, indent=2))
        return 0
    import tkinter as tk

    root = tk.Tk()
    ScannerApp(root, sweep=not args.no_sweep)
    root.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
