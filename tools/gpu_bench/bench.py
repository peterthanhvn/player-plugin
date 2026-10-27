"""Grid bench: N VideoItems playing one clip, per-cell fps + per-GPU engine load.

    python bench.py N TAG [DECODE_MODE]

Environment:
  PLAYER_PLUGIN_SDK   installed SDK root (default <repo>/dist/player-plugin)
  BENCH_URL           clip (default C:\\tmp\\vms_bench\\hevc_4k30_120s.mp4)
  BENCH_MAXFPS        VideoItem.maxRenderFps (default 30)
  BENCH_RENDER_PATH   VideoItem.renderPath of every cell: 0 Auto, 1 VP, 2 Shader (default 0)
  BENCH_W/BENCH_H     window size (default 1600x1000); BENCH_X/BENCH_Y position
  BENCH_WARM          seconds before measuring (default 5)
  BENCH_MEAS          measuring seconds (default 25)
  BENCH_TRACE         seconds between TRACE lines (0 = off). Per cell `idx:B disp/acq`, B is the
                      backend: Q = d3d11va-qt (Qt's GPU), X = d3d11va-shared (secondary GPU),
                      S = software, - = none yet. Each TRACE is followed by a DIST line (cells per
                      backend, process CPU in cores since the last TRACE, free RAM, min/avg fps per
                      backend); both are kept in the JSON "timeline".
  BENCH_LOG           export the native player log (INFO) to this file. At the end the
                      [gpu-probe] lines are parsed into the JSON "probe" (adapter -> vendor).
  BENCH_SLOTS         lay the grid out for at least this many cells (cell size stays put while adding)
  BENCH_ADD           "k:every_s:max": after the measuring window, add k cells every every_s seconds
                      until max cells (or RAM_STOP). Then wait BENCH_ADD_SETTLE
                      (default 30) s and measure again for BENCH_MEAS s (SUMMARY2/BACKEND2/CELL2
                      lines; JSON {"before", "after", "add"}).
  BENCH_QT_VENDOR     vendor Qt runs on (run.ps1 sets it), to tell secondary adapters apart
  BENCH_RAM_STOP_GB   when free RAM falls below this (default 1.0; checked every 5 s) print RAM_STOP,
                      stop any load processes and quit. The result is the WINDOW of DIST rows of the
                      last BENCH_MEAS seconds before the stop; nothing is measured after it.
  BENCH_LOAD          "k:at_s:hold_s:after_s": start k external decode processes (BENCH_LOAD_CMD,
                      default ffmpeg CUDA decode of BENCH_URL, looped, unpaced) at at_s, kill them at
                      at_s+hold_s, quit after after_s more. Replaces the measuring window; the JSON
                      has WINDOW summaries before / during (last 30 s of the load) / after.
  BENCH_OUT           output dir (default <repo>/build/gpu_bench); BENCH_SUFFIX file suffix
  QT_D3D_ADAPTER_INDEX  set by run.ps1 from the vendor (DXGI order is not stable)
  BENCH_WIDGET        1: host grid.qml in a QQuickWidget inside a QMainWindow (the VMS/app path)
                      instead of a QQuickView
  BENCH_GRAB          seconds after start: grab the window's screen pixels (QScreen.grabWindow(0),
                      i.e. what the compositor shows) and print GRAB with the per-cell luma
                      standard deviation (black cell ~ 0); PNG saved next to the JSON
  BENCH_MOVE          "at_s:x:y[:g1,g2,...]": at at_s move the window to (x, y) (QMainWindow.move /
                      QQuickView.setPosition, e.g. onto another monitor), print MOVE with the screen
                      before/after, then GRAB again g1, g2, ... seconds after the move (default 0.5,2,5,15;
                      PNGs suffixed _move<g>) to catch black frames on the new monitor
  BENCH_TOPMOST       1: keep the window above other windows (Qt.WindowStaysOnTopHint), so GRAB sees it
                      even when Windows does not bring a background-started window to the front

Writes <OUT>/<TAG>_n<N><SUFFIX>.json and prints one SUMMARY line with engine
load (busiest single engine of each type, %) for every adapter LUID, labelled
by vendor, plus one BACKEND line per decode backend.
"""
import sys, os, re, json, time, subprocess, threading
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
SDK = Path(os.environ.get("PLAYER_PLUGIN_SDK", REPO / "dist" / "player-plugin"))
sys.path.insert(0, str(SDK / "python"))
sys.path.insert(0, str(HERE))
import psutil
from PySide6.QtCore import QUrl, QTimer
from PySide6.QtGui import QGuiApplication
from PySide6.QtQuick import QQuickView
from player_plugin import configure_engine
import adapters

WIDGET = os.environ.get("BENCH_WIDGET") == "1"

N = int(sys.argv[1]); TAG = sys.argv[2]; MODE = sys.argv[3] if len(sys.argv) > 3 else "HARDWARE_ONLY"
URL = os.environ.get("BENCH_URL", r"C:\tmp\vms_bench\hevc_4k30_120s.mp4")
WARM = float(os.environ.get("BENCH_WARM", "5")); MEAS = float(os.environ.get("BENCH_MEAS", "25"))
TRACE = float(os.environ.get("BENCH_TRACE", "0"))
OUT = Path(os.environ.get("BENCH_OUT", REPO / "build" / "gpu_bench")); OUT.mkdir(parents=True, exist_ok=True)
MAXFPS = int(os.environ.get("BENCH_MAXFPS", "30"))
RENDER_PATH = int(os.environ.get("BENCH_RENDER_PATH", "0"))
W = int(os.environ.get("BENCH_W", "1600")); H = int(os.environ.get("BENCH_H", "1000"))
SLOTS = int(os.environ.get("BENCH_SLOTS", "0"))
ADD = [float(x) for x in os.environ["BENCH_ADD"].split(":")] if os.environ.get("BENCH_ADD") else None
ADD_SETTLE = float(os.environ.get("BENCH_ADD_SETTLE", "30"))
QT_VENDOR = os.environ.get("BENCH_QT_VENDOR", "")
RAM_STOP_GB = float(os.environ.get("BENCH_RAM_STOP_GB", "1.0"))
LOG = os.environ.get("BENCH_LOG")
ENGINES = ("videodecode", "3d", "videoprocessing", "copy")

PS = r"""
$s = Get-Counter -Counter '\GPU Engine(*)\Utilization Percentage','\GPU Adapter Memory(*)\Shared Usage','\GPU Adapter Memory(*)\Dedicated Usage' -SampleInterval 1 -MaxSamples 3
$rows = foreach ($set in $s) { foreach ($c in $set.CounterSamples) { [pscustomobject]@{p=$c.Path; i=$c.InstanceName; v=$c.CookedValue} } }
$rows | ConvertTo-Json -Compress
"""
ctr = {}
LUID_VENDOR = adapters.vendor_by_pdh_luid()

def _luid(inst: str) -> str:
    parts = inst.lower().split("_")
    k = parts.index("luid")
    return f"{parts[k + 1]}_{parts[k + 2]}"

def sample_counters():
    r = subprocess.run(["powershell", "-NoProfile", "-Command", PS], capture_output=True, text=True, timeout=60)
    try:
        rows = json.loads(r.stdout)
    except Exception:
        ctr["error"] = r.stderr[-500:]; return
    eng = {}  # (luid, engine index, type) -> sum over pids and the 3 samples
    mem = {}
    for x in rows:
        inst = x["i"]; v = x["v"]
        if "luid" not in inst.lower():
            continue
        luid = _luid(inst)
        if "utilization percentage" in x["p"].lower():
            parts = inst.lower().split("_")
            et = inst.lower().split("engtype_")[-1].replace(" ", "")
            k = (luid, parts[parts.index("eng") + 1], et); eng[k] = eng.get(k, 0) + v
        else:
            kind = "shared_mb" if "shared" in x["p"].lower() else "dedicated_mb"
            k = (luid, kind); mem[k] = mem.get(k, 0) + v / 1048576
    out = {}
    for (luid, _, et), v in eng.items():
        d = out.setdefault(luid, {"vendor": LUID_VENDOR.get(luid, "?")})
        v3 = v / 3.0
        e = d.setdefault(et, {"max_engine": 0.0, "sum": 0.0})
        e["max_engine"] = round(max(e["max_engine"], v3), 1); e["sum"] = round(e["sum"] + v3, 1)
    ctr["engines"] = out
    ctr["memory"] = {f"{l}:{k}": round(v / 3.0, 1) for (l, k), v in mem.items()}

if WIDGET:
    from PySide6.QtWidgets import QApplication, QMainWindow
    from PySide6.QtQuickWidgets import QQuickWidget
    app = QApplication(sys.argv)
else:
    app = QGuiApplication(sys.argv)
if LOG:
    from player_plugin import logging as player_log
    player_log.start_export(LOG)
if WIDGET:
    win = QMainWindow(); view = QQuickWidget(); win.setCentralWidget(view)
else:
    win = view = QQuickView()
configure_engine(view.engine())
ctx = view.rootContext()
for k, v in (("benchMaxFps", MAXFPS), ("benchN", N), ("benchSlots", SLOTS), ("benchUrl", URL),
             ("benchDecodeMode", MODE), ("benchRenderPath", RENDER_PATH)):
    ctx.setContextProperty(k, v)
view.setResizeMode(view.ResizeMode.SizeRootObjectToView)
win.resize(W, H)
if WIDGET:
    win.move(int(os.environ.get("BENCH_X", "40")), int(os.environ.get("BENCH_Y", "40")))
else:
    win.setPosition(int(os.environ.get("BENCH_X", "40")), int(os.environ.get("BENCH_Y", "40")))
view.setSource(QUrl.fromLocalFile(str(HERE / "grid.qml")))
if view.status() != view.Status.Ready:
    print("QML errors:", [e.toString() for e in view.errors()]); sys.exit(2)
if os.environ.get("BENCH_TOPMOST") == "1":
    from PySide6.QtCore import Qt
    (win.setWindowFlag if WIDGET else win.setFlag)(Qt.WindowType.WindowStaysOnTopHint, True)
win.show()
print("SCREEN", view.screen().name(), view.screen().geometry(), win.pos() if WIDGET else win.position(),
      "widget" if WIDGET else "view", "SDK", SDK, flush=True)

proc = psutil.Process(); frames = [0]
# QQuickWidget renders through an offscreen QQuickWindow that never swaps: count its finished frames.
(view.quickWindow().afterFrameEnd if WIDGET else view.frameSwapped).connect(
    lambda: frames.__setitem__(0, frames[0] + 1))
st = {}
T0 = time.perf_counter(); trace_prev = {}; timeline = []; stopped = {}

COUNTERS = ("frames_decoded", "frames_displayed", "frames_superseded", "drops_early", "drops_late", "drops_queue")

def collect():
    cells = view.rootObject().collect()
    return cells.toVariant() if hasattr(cells, "toVariant") else cells

def backend(c):
    # The 1 s stats map carries the core's actual backend (fallback included).
    return str((c.get("stats") or {}).get("decode_backend") or c.get("decodeBackend") or "")

def letter(be):
    return {"d3d11va-qt": "Q", "d3d11va-shared": "X", "software": "S"}.get(be, "-")

def cpu_seconds():
    t = proc.cpu_times(); return t.user + t.system

def snapshot():
    return [dict({k: (c.get("stats") or {}).get(k) or 0 for k in COUNTERS}, acquired=c.get("acquired") or 0,
                 backend=backend(c)) for c in collect()]

def start_meas():
    st["f"] = frames[0]; st["t"] = time.perf_counter(); st["snap"] = snapshot(); st["cpu"] = cpu_seconds()
    QTimer.singleShot(10000, lambda: threading.Thread(target=sample_counters, daemon=True).start())
    print(f"MEAS_START t={st['t'] - T0:.0f} cells={len(st['snap'])}", flush=True)

def measure(label):
    dt = time.perf_counter() - st["t"]; wfps = (frames[0] - st["f"]) / dt
    cpu_cores = (cpu_seconds() - st["cpu"]) / dt
    cpu = 100.0 * cpu_cores / psutil.cpu_count()
    for _ in range(60):
        if ctr: break
        app.processEvents(); time.sleep(0.5)
    end_snap = snapshot()
    cells = collect()
    # Per-cell counters over the measuring window, per second. Stats arrive every
    # 1 s, so totals lag by up to 1 s at both ends (same lag, rates stay fair).
    # decoded -> published (core frame_slot, "frames_displayed"; of those,
    # "frames_superseded" were replaced before the renderer took them) -> acquired
    # (VideoItem took it in updatePaintNode) vs window frames (render passes).
    start = st["snap"] + [None] * (len(end_snap) - len(st["snap"]))
    for c, a, b in zip(cells, start, end_snap):
        c["backend"] = b["backend"]
        # A cell added during the window has no start snapshot: no rates.
        c["rates"] = {k: round((b[k] - a[k]) / dt, 1) for k in b if k != "backend"} if a else None
        c["backend_stable"] = bool(a) and a["backend"] == b["backend"]
    def g(c, k): return (c.get("stats") or {}).get(k)
    disp = [g(c, "video_display_fps") or 0 for c in cells]
    dec = [g(c, "video_decode_fps") or 0 for c in cells]
    hw = [g(c, "video_display_fps") or 0 for c in cells if c["backend"].startswith("d3d11")] or [0]
    backs = sorted({c["backend"] for c in cells})
    by_be = {}
    for c in cells:
        d = by_be.setdefault(c["backend"] or "-", {"cells": 0, "stable": 0, "disp": [], "dec": [], "acq": []})
        d["cells"] += 1; d["stable"] += c["backend_stable"]
        d["disp"].append(g(c, "video_display_fps") or 0); d["dec"].append(g(c, "video_decode_fps") or 0)
        if c["rates"] and c["backend_stable"]:
            d["acq"].append(c["rates"]["acquired"])
    def mn(v): return round(min(v), 1) if v else None
    def av(v): return round(sum(v) / len(v), 1) if v else None
    per_backend = {be: dict(cells=d["cells"], stable_whole_window=d["stable"], disp_min=mn(d["disp"]),
                            disp_avg=av(d["disp"]), dec_min=mn(d["dec"]), dec_avg=av(d["dec"]),
                            acq_min=mn(d["acq"]), acq_avg=av(d["acq"])) for be, d in by_be.items()}
    paths = [c.get("presentPath") for c in cells]
    reasons = sorted({c.get("presentFallbackReason") for c in cells} - {"", None})
    res = dict(win_size=[W, H], warm_s=WARM, url=URL, tag=TAG, n=len(cells), max_render_fps=MAXFPS,
               render_path=RENDER_PATH, mode=MODE, sdk=str(SDK), adapter_env=os.environ.get("QT_D3D_ADAPTER_INDEX"),
               qt_vendor=QT_VENDOR, adapters=adapters.list_adapters(), screen=view.screen().name(),
               host="widget" if WIDGET else "view", grab=st.get("grab"), grabs=st.get("grabs"), move=st.get("move"),
               meas_start_t=round(st["t"] - T0, 1), meas_s=round(dt, 1), window_fps=round(wfps, 1),
               cpu_pct_of_machine=round(cpu, 1), cpu_cores=round(cpu_cores, 2),
               ram_free_gb=round(psutil.virtual_memory().available / 2**30, 2),
               cell_display_fps_min=round(min(disp), 1), cell_display_fps_avg=round(sum(disp) / len(disp), 1),
               hw_cells=len([c for c in cells if c["backend"].startswith("d3d11")]),
               hw_cell_display_fps_min=round(min(hw), 1), hw_cell_display_fps_avg=round(sum(hw) / len(hw), 1),
               cell_decode_fps_min=round(min(dec), 1), cell_decode_fps_avg=round(sum(dec) / len(dec), 1),
               per_backend=per_backend, decodeBackend=backs, presentPaths=paths, presentFallbackReasons=reasons,
               counters=dict(ctr), cells=cells)
    per = []
    for luid, d in sorted(ctr.get("engines", {}).items()):
        per.append(f"{d['vendor']}[{luid}] " + " ".join(
            f"{et}={d.get(et, {}).get('max_engine', 0.0)}" for et in ENGINES))
    print(f"SUMMARY{label} {TAG} N={len(cells)} mrf={MAXFPS} rp={RENDER_PATH} win={wfps:.1f} "
          f"cell_disp min/avg={min(disp):.1f}/{sum(disp)/len(disp):.1f} "
          f"hw_cells={res['hw_cells']} hw_disp min/avg={min(hw):.1f}/{sum(hw)/len(hw):.1f} "
          f"dec min/avg={min(dec):.1f}/{sum(dec)/len(dec):.1f} backend={backs} fallback={reasons} "
          f"cpu={cpu:.0f}% ({cpu_cores:.2f} cores) ram={res['ram_free_gb']}GB | " + " | ".join(per), flush=True)
    for be, d in sorted(per_backend.items()):
        print(f"BACKEND{label} {be} cells={d['cells']} stable={d['stable_whole_window']} "
              f"disp min/avg={d['disp_min']}/{d['disp_avg']} dec min/avg={d['dec_min']}/{d['dec_avg']} "
              f"acq min/avg={d['acq_min']}/{d['acq_avg']}", flush=True)
    for c in cells:
        r = c["rates"]
        if not r:
            print(f"CELL{label} {c['idx']} {c['backend']} (added during the window)", flush=True); continue
        print(f"CELL{label} {c['idx']} {c['backend']}{'' if c['backend_stable'] else '*'} {c.get('presentPath')} "
              f"dec/s={r['frames_decoded']} pub/s={r['frames_displayed']} sup/s={r['frames_superseded']} "
              f"acq/s={r['acquired']} win/s={wfps:.1f} drops early/late/queue/s={r['drops_early']}/{r['drops_late']}/"
              f"{r['drops_queue']}", flush=True)
    ctr.clear()
    return res

def window_summary(t_from, t_to, label):
    # Stats from the DIST timeline rows in [t_from, t_to]: per backend letter the count range,
    # min of the per-row display/acquired minima, mean of the per-row averages, mean process CPU.
    rows = [r for r in timeline if t_from <= r["t"] <= t_to]
    if not rows:
        return None
    out = dict(t_from=rows[0]["t"], t_to=rows[-1]["t"], rows=len(rows),
               cpu_cores_avg=round(sum(r["cpu_cores"] or 0 for r in rows) / len(rows), 2),
               ram_free_gb_min=min(r["ram_free_gb"] for r in rows))
    for b, key in (("Q", "qt"), ("X", "secondary"), ("S", "software")):
        counts = [r[key] for r in rows]
        d = dict(count_min=min(counts), count_max=max(counts))
        for f in ("disp", "acq"):
            mins = [r[f"{b}_{f}_min"] for r in rows if f"{b}_{f}_min" in r]
            avgs = [r[f"{b}_{f}_avg"] for r in rows if f"{b}_{f}_avg" in r]
            if mins:
                d[f"{f}_min"] = min(mins); d[f"{f}_avg"] = round(sum(avgs) / len(avgs), 1)
        out[b] = d
    print(f"WINDOW{label} t={out['t_from']:.0f}..{out['t_to']:.0f} rows={out['rows']} cpu_cores={out['cpu_cores_avg']} "
          f"ram_min={out['ram_free_gb_min']}GB " + " ".join(
              f"{b}:n={out[b]['count_min']}-{out[b]['count_max']} disp_min/avg={out[b].get('disp_min')}/"
              f"{out[b].get('disp_avg')} acq_min/avg={out[b].get('acq_min')}/{out[b].get('acq_avg')}"
              for b in ("Q", "X", "S")), flush=True)
    return out

def finish():
    if st.get("done"):
        return
    res = measure("")
    if ADD and not stopped.get("ram"):
        st["before"] = res; start_add(); return
    write_and_quit(res)

def write_and_quit(res):
    if st.get("done"):
        return
    st["done"] = True
    stop_load()
    if "before" in st:
        res = dict(before=st["before"], after=res, add=st.get("add", {}))
    res["timeline"] = timeline; res["stopped"] = stopped
    if LOG:
        try:
            res["probe"] = parse_log(LOG)
        except Exception as e:  # keep the measurements even if the log is unreadable
            res["log_error"] = repr(e)
    (OUT / f"{TAG}_n{N}{os.environ.get('BENCH_SUFFIX', '')}.json").write_text(json.dumps(res, indent=1, default=str))
    app.quit()

# ---- native log: [gpu-probe] lines (adapter -> vendor) ----
LOG_TS = re.compile(r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}) - \w+\s+- (.*)$")
KV = re.compile(r"(\w+)=(\S+)")
VENDOR_IDS = {"0x8086": "intel", "0x10de": "nvidia", "0x1002": "amd"}

def parse_log(path):
    probe = {}
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = LOG_TS.match(line.rstrip("\n"))
            if not m:
                continue
            msg = m.group(2)
            if msg.startswith("[ffmpeg] "):  # FFmpeg-routed lines carry this prefix
                msg = msg[9:]
            kv = dict(KV.findall(msg))
            if msg.startswith("[gpu-probe] adapter=") and "vendor" in kv:
                probe[int(kv["adapter"])] = VENDOR_IDS.get(kv["vendor"], kv["vendor"])
    return probe

# ---- add phase ----
def start_add():
    k, every, mx = ADD
    st["add"] = {"started_t": round(time.perf_counter() - T0, 1), "steps": []}
    print(f"ADD_START t={st['add']['started_t']} k={k:.0f} every={every:.0f}s max={mx:.0f}", flush=True)
    add_tick()

def add_tick():
    k, every, mx = ADD
    if st.get("done"):
        return
    n = view.rootObject().property("n")
    if n >= mx or stopped.get("ram"):
        st["add"].update(final_cells=n, stop_t=round(time.perf_counter() - T0, 1))
        print(f"ADD_STOP t={st['add']['stop_t']} cells={n} ram_stop={bool(stopped.get('ram'))}",
              flush=True)
        QTimer.singleShot(int(ADD_SETTLE * 1000), start_meas)
        QTimer.singleShot(int((ADD_SETTLE + MEAS) * 1000), lambda: write_and_quit(measure("2")))
        return
    add = int(min(k, mx - n))
    view.rootObject().addCells(add)
    st["add"]["steps"].append({"t": round(time.perf_counter() - T0, 1), "added": add, "cells": n + add})
    print(f"ADD t={time.perf_counter() - T0:.0f} +{add} -> {n + add} cells", flush=True)
    QTimer.singleShot(int(every * 1000), add_tick)

def trace():
    # Per cell: backend letter, stats display fps / acquired fps since the last TRACE.
    cells = collect()
    now = time.perf_counter(); dt = now - trace_prev.get("t", T0)
    cpu_s = cpu_seconds(); cores = (cpu_s - trace_prev["cpu"]) / dt if "cpu" in trace_prev else None
    trace_prev["cpu"] = cpu_s
    parts = []; counts = {"Q": 0, "X": 0, "S": 0, "-": 0}; fps = {"Q": [], "X": [], "S": []}
    for c in cells:
        s = c.get("stats") or {}
        a = c.get("acquired") or 0
        acq = (a - trace_prev.get(c["idx"], 0)) / dt; trace_prev[c["idx"]] = a
        b = letter(backend(c)); counts[b] += 1
        d = s.get("video_display_fps") or 0
        if b in fps:
            fps[b].append((d, acq))
        parts.append(f"{c['idx']}:{b}{d:.1f}/{acq:.1f}")
    trace_prev["t"] = now
    ram = psutil.virtual_memory().available / 2**30
    row = dict(t=round(now - T0, 1), wall=time.strftime('%H:%M:%S'), qt=counts["Q"], secondary=counts["X"],
               software=counts["S"], none=counts["-"], cpu_cores=None if cores is None else round(cores, 2),
               ram_free_gb=round(ram, 2), cells=parts)
    for b, v in fps.items():
        if v:
            row[f"{b}_disp_min"] = round(min(x for x, _ in v), 1)
            row[f"{b}_disp_avg"] = round(sum(x for x, _ in v) / len(v), 1)
            row[f"{b}_acq_min"] = round(min(y for _, y in v), 1)
            row[f"{b}_acq_avg"] = round(sum(y for _, y in v) / len(v), 1)
    timeline.append(row)
    print(f"TRACE t={now - T0:.0f} wall={row['wall']} " + " ".join(parts), flush=True)
    print(f"DIST t={now - T0:.0f} qt={counts['Q']} secondary={counts['X']} software={counts['S']} "
          f"none={counts['-']} cpu_cores={row['cpu_cores']} ram_free={ram:.2f}GB " + " ".join(
              f"{b}:disp={row[f'{b}_disp_min']}/{row[f'{b}_disp_avg']} acq={row[f'{b}_acq_min']}/{row[f'{b}_acq_avg']}"
              for b in ("Q", "X", "S") if f"{b}_disp_min" in row), flush=True)

def ram_guard():
    ram = psutil.virtual_memory().available / 2**30
    if ram >= RAM_STOP_GB or stopped.get("ram") or st.get("done"):
        return
    stopped["ram"] = dict(t=round(time.perf_counter() - T0, 1), ram_free_gb=round(ram, 2),
                          cells=view.rootObject().property("n"))
    print(f"RAM_STOP t={stopped['ram']['t']} free={ram:.2f}GB cells={stopped['ram']['cells']}", flush=True)
    stop_load()
    # Do not measure now: with RAM exhausted the cells stall and the numbers describe the
    # exhaustion, not the placement. Report the last MEAS seconds of DIST rows before the stop.
    t = stopped["ram"]["t"]
    res = dict(tag=TAG, n=view.rootObject().property("n"), mode=MODE, url=URL, qt_vendor=QT_VENDOR,
               measured="timeline window before RAM_STOP",
               window=window_summary(t - MEAS - 5, t - 0.1, ""))
    write_and_quit(res)

# ---- external NVDEC load (stage 3 step 2) ----
# BENCH_LOAD="k:at_s:hold_s:after_s": at t=at_s start k copies of BENCH_LOAD_CMD (default: ffmpeg
# CUDA decode of BENCH_URL, looped, unpaced), stop them at at_s+hold_s, quit at at_s+hold_s+after_s.
# Only the processes started here are killed. WINDOW lines: before / during (last 30 s) / after.
# Frames stay on the GPU (cuda output, no extra frames, one thread): ~0.5 GB RAM per process.
# Unpaced, because one real-time 4K30 stream is only ~12 % of a GTX 1650's NVDEC; BENCH_LOAD_RE=1 adds -re.
LOAD = [float(x) for x in os.environ["BENCH_LOAD"].split(":")] if os.environ.get("BENCH_LOAD") else None
LOAD_CMD = os.environ.get("BENCH_LOAD_CMD", r"C:\ffmpeg\bin\ffmpeg.exe -hide_banner -loglevel error -threads 1 "
                          r"-hwaccel cuda -hwaccel_output_format cuda -extra_hw_frames 0 -stream_loop -1 "
                          + ("-re " if os.environ.get("BENCH_LOAD_RE") == "1" else "") + "-i {url} -f null -")
load_procs = []

def start_load():
    k = int(LOAD[0]); cmd = LOAD_CMD.format(url=URL)
    for _ in range(k):
        load_procs.append(subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    st["load"] = dict(start_t=round(time.perf_counter() - T0, 1), k=k, cmd=cmd, pids=[p.pid for p in load_procs])
    print(f"LOAD_START t={st['load']['start_t']} k={k} pids={st['load']['pids']}", flush=True)

def stop_load():
    if not load_procs:
        return
    for p in load_procs:
        if p.poll() is None:
            p.kill()
    st["load"]["stop_t"] = round(time.perf_counter() - T0, 1)
    print(f"LOAD_STOP t={st['load']['stop_t']}", flush=True)
    load_procs.clear()

def finish_load():
    if st.get("done"):
        return
    k, at, hold, after = LOAD
    res = dict(tag=TAG, n=view.rootObject().property("n"), mode=MODE, url=URL, qt_vendor=QT_VENDOR,
               load=st.get("load"), measured="timeline windows",
               before=window_summary(at - 60, at - 0.1, "_before"),
               during=window_summary(at + hold - 30, at + hold - 0.1, "_during"),
               after=window_summary(at + hold + after - 30, at + hold + after, "_after"))
    write_and_quit(res)

if LOAD:
    QTimer.singleShot(int(LOAD[1] * 1000), start_load)
    QTimer.singleShot(int((LOAD[1] + LOAD[2]) * 1000), stop_load)
    QTimer.singleShot(int((LOAD[1] + LOAD[2] + LOAD[3]) * 1000 + 1500), finish_load)

def grab(label=""):
    # Screen pixels of the view (what the user sees, after any cross-adapter copy), per cell luma std.
    top_left = view.mapToGlobal(view.rect().topLeft()) if WIDGET else view.position()
    scr = view.screen(); g = scr.geometry()
    img = scr.grabWindow(0, top_left.x() - g.x(), top_left.y() - g.y(), view.width(), view.height()).toImage()
    path = OUT / f"{TAG}_n{N}{os.environ.get('BENCH_SUFFIX', '')}_grab{label}.png"; img.save(str(path))
    cells = collect(); out = []
    dpr = img.devicePixelRatio() or 1.0
    root = view.rootObject(); cols = root.property("cols"); rows = root.property("rows")
    cw = img.width() / cols; ch = img.height() / rows
    for c in cells:
        x0 = int((c["idx"] % cols) * cw); y0 = int((c["idx"] // cols) * ch)
        vals = []
        for y in range(y0 + 4, int(y0 + ch) - 4, 6):
            for x in range(x0 + 4, int(x0 + cw) - 4, 6):
                p = img.pixelColor(x, y); vals.append(0.299 * p.red() + 0.587 * p.green() + 0.114 * p.blue())
        m = sum(vals) / len(vals); sd = (sum((v - m) ** 2 for v in vals) / len(vals)) ** 0.5
        out.append(dict(idx=c["idx"], mean=round(m, 1), std=round(sd, 1)))
    d = dict(t=round(time.perf_counter() - T0, 1), png=str(path), size=[img.width(), img.height()], dpr=dpr,
             screen=scr.name(), cells=out)
    if label:
        st.setdefault("grabs", []).append(dict(d, label=label))
    else:
        st["grab"] = d
    print(f"GRAB{label} t={d['t']} screen={scr.name()} {img.width()}x{img.height()} " +
          " ".join(f"{o['idx']}:mean={o['mean']}/std={o['std']}" for o in out), flush=True)

if os.environ.get("BENCH_GRAB"):
    QTimer.singleShot(int(float(os.environ["BENCH_GRAB"]) * 1000), grab)

def move_window(x, y, grabs):
    before = view.screen().name()
    (win.move if WIDGET else win.setPosition)(x, y)
    app.processEvents()
    pos = win.pos() if WIDGET else win.position()
    st["move"] = dict(t=round(time.perf_counter() - T0, 1), to=[x, y], screen_before=before,
                      screen_after=view.screen().name(), pos=[pos.x(), pos.y()])
    print(f"MOVE t={st['move']['t']} to={x},{y} pos={pos.x()},{pos.y()} screen {before} -> "
          f"{view.screen().name()}", flush=True)
    for g in grabs:
        QTimer.singleShot(int(g * 1000), lambda g=g: grab(f"_move{g:g}"))

if os.environ.get("BENCH_MOVE"):
    _mv = os.environ["BENCH_MOVE"].split(":")
    _grabs = [float(v) for v in _mv[3].split(",")] if len(_mv) > 3 else [0.5, 2, 5, 15]
    QTimer.singleShot(int(float(_mv[0]) * 1000), lambda: move_window(int(_mv[1]), int(_mv[2]), _grabs))
if TRACE > 0:
    trace_timer = QTimer(); trace_timer.timeout.connect(trace); trace_timer.start(int(TRACE * 1000))
ram_timer = QTimer(); ram_timer.timeout.connect(ram_guard); ram_timer.start(5000)
if not LOAD:
    QTimer.singleShot(int(WARM * 1000), start_meas)
    QTimer.singleShot(int((WARM + MEAS) * 1000), finish)
app.exec()
os._exit(0)
