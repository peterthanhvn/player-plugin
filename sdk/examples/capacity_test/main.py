"""Capacity test: how many streams this machine plays in realtime with the Player plugin.

Opens N copies of a source in a QQuickWidget grid (the VMS rendering path), shows
per-cell display fps, per-GPU engine load (PDH) and RAM/CPU, and can ramp up
automatically until cells stop keeping up.

    python main.py [--src FILE_OR_URL]... [--count N] [--auto] [--step 2]
                   [--settle 25] [--max 60] [--threshold 0.9] [--mode AUTO]
                   [--max-fps 30] [--ram-stop 1.0] [--csv FILE] [--quit-on-done]

A step PASSES when every cell shows >= threshold x expected fps (expected =
min(source fps, max render fps)) for the whole measuring window. --auto stops at
the first failing step (confirmed once) or when free RAM falls below --ram-stop GB
(default 1.0; 0 disables the check), and reports the last passing count.

Ctrl-C or closing the window stops. Results are also printed to stdout.
"""
from __future__ import annotations

import argparse
import csv
import json
import os
import subprocess
import sys
import threading
import time
from pathlib import Path

from PySide6.QtCore import QObject, Qt, QTimer, QUrl, Signal
from PySide6.QtQuickWidgets import QQuickWidget
from PySide6.QtWidgets import (QApplication, QCheckBox, QHBoxLayout, QLabel, QMainWindow,
                               QPlainTextEdit, QPushButton, QSpinBox, QSplitter, QVBoxLayout,
                               QWidget)

SDK_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(SDK_ROOT / "python"))

from player_plugin import configure_engine, prepare  # noqa: E402
from player_plugin import render_adapter  # noqa: E402

HERE = Path(__file__).resolve().parent

# --------------------------------------------------------------------- system probes
PDH = r"""
$s = Get-Counter -Counter '\GPU Engine(*)\Utilization Percentage' -SampleInterval 1 -MaxSamples 2 -ErrorAction SilentlyContinue
$rows = foreach ($set in $s) { foreach ($c in $set.CounterSamples) { [pscustomobject]@{i=$c.InstanceName; v=$c.CookedValue} } }
$o = Get-CimInstance Win32_OperatingSystem
$cpu = (Get-Counter '\Processor(_Total)\% Processor Time' -SampleInterval 1 -MaxSamples 1).CounterSamples[0].CookedValue
[pscustomobject]@{rows=$rows; ram_free_mb=[int]($o.FreePhysicalMemory/1024); ram_total_mb=[int]($o.TotalVisibleMemorySize/1024); cpu=$cpu} | ConvertTo-Json -Compress -Depth 4
"""

def gpu_names() -> dict[str, str]:
    """PDH luid key ('0xhhhhhhhh_0xllllllll') -> adapter name, via DXGI EnumAdapters1."""
    import ctypes
    import ctypes.wintypes as wt

    class LUID(ctypes.Structure):
        _fields_ = [("LowPart", wt.DWORD), ("HighPart", wt.LONG)]

    class DESC1(ctypes.Structure):
        _fields_ = [("Description", wt.WCHAR * 128), ("VendorId", wt.UINT), ("DeviceId", wt.UINT),
                    ("SubSysId", wt.UINT), ("Revision", wt.UINT), ("DedicatedVideoMemory", ctypes.c_size_t),
                    ("DedicatedSystemMemory", ctypes.c_size_t), ("SharedSystemMemory", ctypes.c_size_t),
                    ("AdapterLuid", LUID), ("Flags", wt.UINT)]

    def method(obj, index, *argtypes):
        vtbl = ctypes.cast(obj, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
        return ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, *argtypes)(vtbl[index])

    iid = (ctypes.c_ubyte * 16)(*bytes.fromhex("78ae0a776ff2ba4da829253c83d1b387"))  # IDXGIFactory1
    names: dict[str, str] = {}
    factory = ctypes.c_void_p()
    try:
        if ctypes.windll.dxgi.CreateDXGIFactory1(ctypes.byref(iid), ctypes.byref(factory)) != 0:
            return names
        i = 0
        while True:
            adapter = ctypes.c_void_p()
            if method(factory, 12, wt.UINT, ctypes.POINTER(ctypes.c_void_p))(factory, i, ctypes.byref(adapter)) != 0:
                break
            d = DESC1()
            method(adapter, 10, ctypes.POINTER(DESC1))(adapter, ctypes.byref(d))
            method(adapter, 2)(adapter)  # Release
            names[f"0x{d.AdapterLuid.HighPart & 0xFFFFFFFF:08x}_0x{d.AdapterLuid.LowPart:08x}"] = d.Description
            i += 1
        method(factory, 2)(factory)
    except Exception:
        pass
    return names

def sample_system() -> dict:
    """GPU engine load per adapter (busiest engine of each type, summed over processes),
    free RAM, total CPU. Takes ~3 s."""
    try:
        r = subprocess.run(["powershell", "-NoProfile", "-Command", PDH], capture_output=True,
                           text=True, timeout=30, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        data = json.loads(r.stdout)
    except Exception as exc:  # PDH missing, timeout, parse error
        return {"error": str(exc)}
    per = {}  # (luid, engine id, type) -> sum over processes and samples
    for x in data.get("rows") or []:
        inst = x["i"].lower()
        if "luid_" not in inst or "engtype_" not in inst:
            continue
        p = inst.split("_")
        luid = f"{p[p.index('luid') + 1]}_{p[p.index('luid') + 2]}"
        eng = p[p.index("eng") + 1]
        et = inst.split("engtype_")[-1].replace(" ", "")
        per[(luid, eng, et)] = per.get((luid, eng, et), 0.0) + x["v"]
    gpus: dict[str, dict[str, float]] = {}
    for (luid, _, et), v in per.items():
        d = gpus.setdefault(luid, {})
        d[et] = min(100.0, max(d.get(et, 0.0), v / 2.0))
    return {"gpus": gpus, "ram_free_mb": data.get("ram_free_mb", 0),
            "ram_total_mb": data.get("ram_total_mb", 0), "cpu": data.get("cpu", 0.0)}

# --------------------------------------------------------------------- window
class Sampler(QObject):
    done = Signal(dict)

    def start(self):
        threading.Thread(target=lambda: self.done.emit(sample_system()), daemon=True).start()

class Window(QMainWindow):
    def __init__(self, args):
        super().__init__()
        self.args = args
        self.setWindowTitle("Player plugin — capacity test")
        self.names = gpu_names()
        self.sys_info: dict = {}
        self.sampling = False
        self.window_rows: list[list[dict]] = []   # per-second cell snapshots in the current step
        self.results: list[dict] = []
        self.auto = False
        self.step_t0 = 0.0
        self.confirming = False

        self.view = QQuickWidget()
        configure_engine(self.view.engine())
        ctx = self.view.rootContext()
        ctx.setContextProperty("capMaxFps", args.max_fps)
        ctx.setContextProperty("capDecodeMode", args.mode)
        self.view.setResizeMode(QQuickWidget.ResizeMode.SizeRootObjectToView)
        self.view.setSource(QUrl.fromLocalFile(str(HERE / "Grid.qml")))
        if self.view.status() == QQuickWidget.Status.Error:
            raise SystemExit("\n".join(e.toString() for e in self.view.errors()))
        self.root = self.view.rootObject()
        self.root.setSources(args.src)
        self.view.setMinimumSize(640, 400)

        # controls
        self.count_box = QSpinBox(); self.count_box.setRange(1, 256); self.count_box.setValue(args.step)
        add = QPushButton("+ Add"); add.clicked.connect(lambda: self.add(self.count_box.value()))
        rem = QPushButton("− Remove"); rem.clicked.connect(lambda: self.remove(self.count_box.value()))
        self.auto_btn = QPushButton("Auto ramp ▶"); self.auto_btn.clicked.connect(self.toggle_auto)
        overlay = QCheckBox("Overlay"); overlay.setChecked(True)
        overlay.toggled.connect(lambda on: self.root.setProperty("showOverlay", on))
        top = QHBoxLayout()
        for w in (QLabel("Streams:"), self.count_box, add, rem, self.auto_btn, overlay):
            top.addWidget(w)
        top.addStretch(1)
        self.headline = QLabel(); self.headline.setTextFormat(Qt.TextFormat.RichText)
        top.addWidget(self.headline)

        self.status = QLabel(); self.status.setTextFormat(Qt.TextFormat.RichText)
        self.status.setAlignment(Qt.AlignmentFlag.AlignTop)
        self.log = QPlainTextEdit(); self.log.setReadOnly(True); self.log.setMaximumBlockCount(2000)
        side = QWidget(); sl = QVBoxLayout(side); sl.addWidget(self.status); sl.addWidget(QLabel("Log:"))
        sl.addWidget(self.log, 1); side.setMinimumWidth(360)
        split = QSplitter(); split.addWidget(self.view); split.addWidget(side)
        split.setStretchFactor(0, 4); split.setStretchFactor(1, 1)
        central = QWidget(); lay = QVBoxLayout(central); lay.addLayout(top); lay.addWidget(split, 1)
        self.setCentralWidget(central)
        self.resize(1800, 1050)

        self.sampler = Sampler(); self.sampler.done.connect(self.on_sample)
        self.timer = QTimer(self); self.timer.timeout.connect(self.tick); self.timer.start(1000)
        self.csv = open(args.csv, "w", newline="") if args.csv else None
        if self.csv:
            self.csv_w = csv.writer(self.csv)
            self.csv_w.writerow(["streams", "pass", "disp_min", "disp_avg", "hw", "sw", "cpu_pct",
                                 "ram_free_mb", "gpu_load"])
        rs = render_adapter.status()
        self.note(f"Qt render GPU: {self.adapter_text(rs)}")
        self.note(f"source(s): {', '.join(args.src)}")
        self.add(args.count)
        if args.auto:
            QTimer.singleShot(0, self.toggle_auto)

    # ---------------------------------------------------------------- helpers
    def adapter_text(self, rs) -> str:
        if not rs:
            return "default (single GPU or selection unavailable)"
        key = f"0x{rs.luid[1] & 0xFFFFFFFF:08x}_0x{rs.luid[0]:08x}" if rs.luid else ""
        name = self.names.get(key, key or "?")
        return f"{name} (reason={rs.reason}, in_time={rs.in_time}, applied={rs.applied})"

    def note(self, text: str):
        line = f"[{time.strftime('%H:%M:%S')}] {text}"
        self.log.appendPlainText(line); print(line, flush=True)

    def cells(self) -> list[dict]:
        v = self.root.collect()
        return v.toVariant() if hasattr(v, "toVariant") else v

    def n(self) -> int:
        return int(self.root.property("n"))

    def add(self, k: int):
        self.root.addCells(k); self.reset_window(); self.note(f"streams -> {self.n()}")

    def remove(self, k: int):
        self.root.removeCells(k); self.reset_window(); self.note(f"streams -> {self.n()}")

    def reset_window(self):
        self.window_rows = []; self.step_t0 = time.monotonic()

    @staticmethod
    def expected(stats: dict, max_fps: int) -> float:
        return float(max_fps)  # file/camera fps is not in the stats map; maxRenderFps caps display

    # ---------------------------------------------------------------- loop
    def tick(self):
        if not self.sampling:
            self.sampling = True; self.sampler.start()
        cells = self.cells()
        elapsed = time.monotonic() - self.step_t0
        if elapsed >= self.args.warm:
            self.window_rows.append(cells)
        self.update_status(cells, elapsed)
        if self.auto and elapsed >= self.args.warm + self.args.settle:
            self.finish_step()

    def on_sample(self, info: dict):
        self.sys_info = info; self.sampling = False
        ram = info.get("ram_free_mb", 0)
        stop_gb = self.args.ram_stop
        if self.auto and stop_gb > 0 and ram and ram < stop_gb * 1024:
            self.note(f"free RAM {ram} MB < {stop_gb:g} GB — stopping the ramp (RAM limit)")
            self.stop_auto("RAM limit")
            # Give the memory back: drop the step that crossed the limit.
            self.remove(self.args.step)

    def judge(self) -> dict:
        thr = self.args.threshold * self.args.max_fps
        mins: dict[int, float] = {}
        sums: dict[int, list[float]] = {}
        backends: dict[int, str] = {}
        for row in self.window_rows:
            for c in row:
                s = c.get("stats") or {}
                f = float(s.get("video_display_fps") or 0)
                mins[c["idx"]] = min(mins.get(c["idx"], 1e9), f)
                sums.setdefault(c["idx"], []).append(f)
                backends[c["idx"]] = s.get("decode_backend") or c.get("decodeBackend") or "-"
        n = self.n()
        bad = [i for i in range(n) if mins.get(i, 0) < thr]
        allmin = min(mins.values()) if mins else 0
        avg = sum(sum(v) / len(v) for v in sums.values()) / max(1, len(sums))
        hw = sum(1 for b in backends.values() if b.startswith("d3d11"))
        return dict(streams=n, ok=not bad and len(mins) == n, bad=bad, disp_min=round(allmin, 1),
                    disp_avg=round(avg, 1), hw=hw, sw=sum(1 for b in backends.values() if b == "software"),
                    backends=backends)

    def finish_step(self):
        r = self.judge()
        r.update(cpu=round(self.sys_info.get("cpu", 0)), ram_free_mb=self.sys_info.get("ram_free_mb", 0),
                 gpu=self.gpu_summary())
        verdict = "PASS" if r["ok"] else f"FAIL ({len(r['bad'])} cell(s) < {self.args.threshold:.0%})"
        self.note(f"step {r['streams']} streams: {verdict} display min/avg={r['disp_min']}/{r['disp_avg']} "
                  f"GPU={r['hw']} CPU={r['sw']} cpu={r['cpu']}% ram_free={r['ram_free_mb']}MB | {r['gpu']}")
        if self.csv:
            self.csv_w.writerow([r["streams"], int(r["ok"]), r["disp_min"], r["disp_avg"], r["hw"], r["sw"],
                                 r["cpu"], r["ram_free_mb"], r["gpu"]]); self.csv.flush()
        self.results.append(r)
        if r["ok"]:
            self.confirming = False
            if self.n() + self.args.step > self.args.max:
                self.stop_auto("max reached"); return
            self.add(self.args.step)
        elif not self.confirming:
            self.confirming = True
            self.note("confirming the failure: measuring the same count once more")
            self.reset_window()
        else:
            self.stop_auto("cells fell behind")

    def toggle_auto(self):
        if self.auto:
            self.stop_auto("stopped by user"); return
        self.auto = True; self.confirming = False; self.auto_btn.setText("Stop ramp ■")
        self.reset_window()
        self.note(f"auto ramp: +{self.args.step} every {self.args.warm + self.args.settle:.0f} s "
                  f"(warm {self.args.warm:.0f} s + measure {self.args.settle:.0f} s), pass >= "
                  f"{self.args.threshold:.0%} of {self.args.max_fps} fps")

    def stop_auto(self, why: str):
        if not self.auto:
            return
        self.auto = False; self.auto_btn.setText("Auto ramp ▶")
        passed = [r["streams"] for r in self.results if r["ok"]]
        best = max(passed) if passed else 0
        self.note(f"RESULT max streams in realtime = {best} ({why})")
        self.headline.setText(f"<b style='font-size:15px'>RESULT: {best} streams</b>")
        if self.args.quit_on_done:
            QTimer.singleShot(500, self.close)

    def gpu_summary(self) -> str:
        parts = []
        for luid, eng in sorted((self.sys_info.get("gpus") or {}).items()):
            name = self.names.get(luid, luid)
            short = "Intel" if "intel" in name.lower() else ("NVIDIA" if "nvidia" in name.lower() else
                    ("AMD" if "amd" in name.lower() or "radeon" in name.lower() else name[:12]))
            vals = " ".join(f"{k}={eng.get(k, 0):.0f}" for k in ("videodecode", "3d", "videoprocessing", "copy")
                            if eng.get(k, 0) >= 0.5)
            if vals:
                parts.append(f"{short}[{vals}]")
        return " ".join(parts) or "-"

    def update_status(self, cells: list[dict], elapsed: float):
        by_be: dict[str, list[float]] = {}
        for c in cells:
            s = c.get("stats") or {}
            be = s.get("decode_backend") or c.get("decodeBackend") or "-"
            by_be.setdefault(be, []).append(float(s.get("video_display_fps") or 0))
        thr = self.args.threshold * self.args.max_fps
        rows = []
        for be, v in sorted(by_be.items()):
            lo = min(v); col = "#2e7d32" if lo >= thr else "#c62828"
            rows.append(f"<tr><td>{be}</td><td align=right>{len(v)}</td>"
                        f"<td align=right style='color:{col}'>{lo:.1f}</td>"
                        f"<td align=right>{sum(v) / len(v):.1f}</td></tr>")
        gpu_rows = []
        for luid, eng in sorted((self.sys_info.get("gpus") or {}).items()):
            name = self.names.get(luid, luid)
            cells_txt = "".join(
                f"<td align=right style='color:{'#c62828' if eng.get(k, 0) >= 90 else '#000'}'>{eng.get(k, 0):.0f}%</td>"
                for k in ("videodecode", "3d", "videoprocessing", "copy"))
            gpu_rows.append(f"<tr><td>{name[:26]}</td>{cells_txt}</tr>")
        si = self.sys_info
        ram = si.get("ram_free_mb", 0)
        phase = ("warm-up" if elapsed < self.args.warm else "measuring") if self.auto else "manual"
        self.status.setText(
            f"<b>Streams: {self.n()}</b> &nbsp; ({phase}, {elapsed:.0f} s)<br>"
            f"pass: every cell ≥ {thr:.1f} fps<br><br>"
            "<table cellspacing=4><tr><th align=left>backend</th><th>cells</th><th>min fps</th><th>avg</th></tr>"
            + "".join(rows) + "</table><br>"
            "<table cellspacing=4><tr><th align=left>GPU</th><th>decode</th><th>3D</th><th>VP</th><th>copy</th></tr>"
            + "".join(gpu_rows) + "</table><br>"
            f"CPU: {si.get('cpu', 0):.0f}% &nbsp; RAM free: {ram / 1024:.1f} / {si.get('ram_total_mb', 0) / 1024:.1f} GB")
        if not self.auto:
            self.headline.setText(f"<b>{self.n()} streams</b>")

    def closeEvent(self, e):
        self.timer.stop()
        if self.auto:
            self.stop_auto("window closed")
        if self.csv:
            self.csv.close()
        super().closeEvent(e)

def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--src", action="append", help="file or RTSP URL (repeat to mix sources)")
    ap.add_argument("--count", type=int, default=4, help="streams opened at start (default 4)")
    ap.add_argument("--auto", action="store_true", help="start the auto ramp immediately")
    ap.add_argument("--step", type=int, default=2, help="streams added per ramp step (default 2)")
    ap.add_argument("--warm", type=float, default=20, help="seconds ignored after each step (default 20)")
    ap.add_argument("--settle", type=float, default=25, help="measuring seconds per step (default 25)")
    ap.add_argument("--max", type=int, default=80, help="stop the ramp at this many streams")
    ap.add_argument("--threshold", type=float, default=0.9, help="pass ratio of expected fps (default 0.9)")
    ap.add_argument("--mode", default="AUTO", choices=["AUTO", "HARDWARE_ONLY", "SOFTWARE_ONLY"])
    ap.add_argument("--max-fps", type=int, default=30, help="VideoItem.maxRenderFps / expected fps (default 30)")
    ap.add_argument("--ram-stop", type=float, default=1.0,
                    help="stop the ramp when free RAM falls below this many GB (default 1.0, 0 = never)")
    ap.add_argument("--csv", help="write one row per ramp step")
    ap.add_argument("--quit-on-done", action="store_true", help="close when the ramp ends")
    args = ap.parse_args()
    if not args.src:
        ap.error("--src is required (file path or rtsp://...)")
    args.src = [s if "://" in s else str(Path(s).resolve()) for s in args.src]

    app = QApplication(sys.argv[:1])
    prepare()  # loads the plugin: Qt's render GPU is chosen here, before any window exists
    win = Window(args)
    win.show()
    return app.exec()

if __name__ == "__main__":
    raise SystemExit(main())
