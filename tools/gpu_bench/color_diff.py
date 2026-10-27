"""Colour check: VideoItem drawn by the video processor vs the NV12 shader.

    .\run.ps1 -Vendor intel -Script color_diff.py -Tag color      (clip: BENCH_COLOR_URL)

Make the clip once (static SMPTE HD bars, so every frame is identical):
    ffmpeg -f lavfi -i smptehdbars=size=3840x2160:rate=30 -t 20 -c:v libx265 -pix_fmt yuv420p bars_4k30.mp4

One 800x500 cell, HARDWARE_ONLY. For renderPath VideoProcessor (1) then
Shader (2): play to 2.0 s, pause, check presentPath, grabWindow().
Gate: p99 |d| per channel over FLAT pixels (5x5 neighbourhood of the VP image
varies by <= 2) must be <= 6/255. Edges differ by design (VP and the shader
use different downscale filters), so the all-pixel p99 and the edge fraction
are informational. Flat patches whose mean differs by > 3 are listed.
Images go to BENCH_OUT (default <repo>/build/gpu_bench).
"""
import sys, os, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
SDK = Path(os.environ.get("PLAYER_PLUGIN_SDK", REPO / "dist" / "player-plugin"))
sys.path.insert(0, str(SDK / "python"))
import numpy as np
from PySide6.QtCore import QUrl, QTimer
from PySide6.QtGui import QGuiApplication, QImage
from PySide6.QtQuick import QQuickView
from player_plugin import configure_engine

CLIP = os.environ.get("BENCH_COLOR_URL", r"C:\tmp\vms_bench\bars_4k30.mp4")
OUT = Path(os.environ.get("BENCH_OUT", REPO / "build" / "gpu_bench")); OUT.mkdir(parents=True, exist_ok=True)
LIMIT = 6          # gate: p99 |d| on flat pixels, every channel
FLAT_TOL = 2       # flat = 5x5 neighbourhood of the VP image varies by <= 2
PATCH_TOL = 3      # list flat patches whose mean differs by more than this
PAUSE_AT = 2.0

QML = b"""
import QtQuick
import Player 1.0
Rectangle {
    color: "black"
    function info() { return { paused: v.paused, position: v.position, state: v.state, path: v.presentPath }; }
    function toggle() { v.togglePlay(); }
    function setPath(p) { v.renderPath = p; return v.renderPath; }
    VideoItem {
        id: v
        anchors.fill: parent
        maxRenderFps: 60
        renderPath: VideoItem.RenderVideoProcessor
        sourceConfig: ({ url: clipUrl, seekTime: 0.0, source: 1, urlSource: 0,
                         decodeMode: "HARDWARE_ONLY", softwareCodecThreadCount: 1 })
    }
}
"""

app = QGuiApplication(sys.argv)
view = QQuickView()
configure_engine(view.engine())
view.rootContext().setContextProperty("clipUrl", CLIP)
view.setResizeMode(QQuickView.SizeRootObjectToView)
view.resize(800, 500)
view.setPosition(40, 40)
qml_file = OUT / "color_diff.qml"; qml_file.write_bytes(QML)
view.setSource(QUrl.fromLocalFile(str(qml_file)))
if view.status() != QQuickView.Ready:
    print("QML errors:", [e.toString() for e in view.errors()]); sys.exit(2)
view.show()
root = view.rootObject()


def info():
    r = root.info()
    return r.toVariant() if hasattr(r, "toVariant") else r


def wait(pred, timeout):
    end = time.perf_counter() + timeout
    while time.perf_counter() < end:
        app.processEvents()
        if pred(): return True
        time.sleep(0.005)
    return False


def capture(render_path, name):
    root.setPath(render_path)
    if info()["paused"]:
        root.toggle()
    start = info()["position"] or 0.0
    # play on to PAUSE_AT (or one more second if already past it) so frames flow on the new path
    target = PAUSE_AT if start < PAUSE_AT - 0.5 else start + 1.0
    if not wait(lambda: (info()["position"] or 0.0) >= target, 30):
        raise SystemExit(f"COLOR FAIL: playback never reached {target:.1f}s (state={info()['state']})")
    root.toggle()
    wait(lambda: False, 0.5)  # let the paused frame settle
    path = info()["path"]
    img = view.grabWindow().convertToFormat(QImage.Format_RGB888)
    img.save(str(OUT / f"color_{name}.png"))
    w, h = img.width(), img.height()
    a = np.frombuffer(img.constBits(), np.uint8, count=img.bytesPerLine() * h).reshape(h, img.bytesPerLine())
    return path, a[:, : w * 3].reshape(h, w, 3).astype(np.int16), info()["position"]


def flat_mask(img, radius=2, tol=FLAT_TOL):
    """Pixels whose (2r+1)x(2r+1) neighbourhood in img varies by <= tol in every channel."""
    h, w, _ = img.shape
    p = np.pad(img, ((radius, radius), (radius, radius), (0, 0)), mode="edge")
    lo = img.copy(); hi = img.copy()
    for dy in range(2 * radius + 1):
        for dx in range(2 * radius + 1):
            win = p[dy:dy + h, dx:dx + w]
            np.minimum(lo, win, out=lo); np.maximum(hi, win, out=hi)
    return ((hi - lo) <= tol).all(-1)


def patches(mask, img, min_px=200):
    """Connected flat regions (4-neighbour) of one VP colour, largest first."""
    h, w = mask.shape
    label = np.full((h, w), -1, np.int32)
    out = []
    for y0, x0 in zip(*np.nonzero(mask)):
        if label[y0, x0] >= 0:
            continue
        ref = img[y0, x0]; idx = len(out); stack = [(y0, x0)]; label[y0, x0] = idx; pix = []
        while stack:
            y, x = stack.pop(); pix.append((y, x))
            for ny, nx in ((y + 1, x), (y - 1, x), (y, x + 1), (y, x - 1)):
                if 0 <= ny < h and 0 <= nx < w and label[ny, nx] < 0 and mask[ny, nx]                         and np.abs(img[ny, nx] - ref).max() <= FLAT_TOL:
                    label[ny, nx] = idx; stack.append((ny, nx))
        out.append(pix)
    return [np.array(p) for p in out if len(p) >= min_px]


def run():
    vp_path, vp, vp_pos = capture(1, "vp")
    sh_path, sh, sh_pos = capture(2, "shader")
    d = np.abs(vp - sh)
    p99_all = [float(np.percentile(d[..., c], 99)) for c in range(3)]
    flat = flat_mask(vp)
    p99 = [float(np.percentile(d[..., c][flat], 99)) for c in range(3)]
    ok = vp_path == "vp" and sh_path == "shader" and max(p99) <= LIMIT
    print(f"COLOR clip={Path(CLIP).name} vp@{vp_pos:.2f}s path={vp_path} shader@{sh_pos:.2f}s path={sh_path} "
          f"size={vp.shape[1]}x{vp.shape[0]} GATE flat p99 |d| R={p99[0]:.0f} G={p99[1]:.0f} B={p99[2]:.0f} "
          f"limit={LIMIT} -> {'PASS' if ok else 'FAIL'}", flush=True)
    print(f"COLOR_INFO all-pixel p99 R={p99_all[0]:.0f} G={p99_all[1]:.0f} B={p99_all[2]:.0f} "
          f"edge_frac={1 - flat.mean():.3f} (flat = 5x5 VP range <= {FLAT_TOL})", flush=True)
    for pix in patches(flat, vp):
        ys, xs = pix[:, 0], pix[:, 1]
        mv = vp[ys, xs].mean(0); ms = sh[ys, xs].mean(0)
        if np.abs(mv - ms).max() > PATCH_TOL:
            print(f"COLOR_PATCH x={xs.min()}-{xs.max()} y={ys.min()}-{ys.max()} px={len(pix)} "
                  f"vp={np.round(mv, 1).tolist()} shader={np.round(ms, 1).tolist()}", flush=True)
    app.quit()


QTimer.singleShot(0, run)
app.exec()
os._exit(0)
