"""VideoItem.renderPath / presentPath properties (no GPU, no video).
Usage: python -B tests/test_render_path_property.py <sdk-root>
Runs offscreen with the software scene graph; the shader draw itself is
covered by test_nv12_shader (C++, real D3D11 devices).
"""
import os
import sys
from pathlib import Path

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
os.environ.setdefault("QSG_RHI_BACKEND", "software")
os.environ["QT_QUICK_BACKEND"] = "software"


def main() -> int:
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    sdk = Path(sys.argv[1]).resolve()
    sys.path.insert(0, str(sdk / "python"))
    from PySide6.QtCore import QMetaObject, Q_ARG, QUrl
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtQml import QQmlComponent, QQmlEngine
    from player_plugin import configure_engine

    app = QGuiApplication([])
    engine = QQmlEngine()
    configure_engine(engine)
    component = QQmlComponent(engine)
    component.setData(b"""
    import QtQuick
    import Player 1.0
    VideoItem {
        property int changes: 0
        onRenderPathChanged: changes++
        readonly property int autoValue: VideoItem.RenderAuto
        readonly property int vpValue: VideoItem.RenderVideoProcessor
        readonly property int shaderValue: VideoItem.RenderShader
        // The enum-typed property is read/written through QML: PySide has no
        // converter for VideoItem::RenderPath in QObject.property().
        readonly property int pathValue: renderPath
        function setPath(v) { renderPath = v }
    }
    """, QUrl("file:///render-path-test.qml"))
    item = component.create()
    failures = []

    def check(cond, what):
        if not cond:
            failures.append(what)
            print("FAIL", what)

    check(item is not None, f"component created: {component.errors()}")
    if item is None:
        return 1
    check(item.property("pathValue") == 0, "renderPath defaults to Auto (0)")
    check((item.property("autoValue"), item.property("vpValue"),
           item.property("shaderValue")) == (0, 1, 2), "RenderPath enum values")
    check(item.property("presentPath") == "", "presentPath empty without a frame")

    QMetaObject.invokeMethod(item, "setPath", Q_ARG("QVariant", 2))
    check(item.property("pathValue") == 2, "renderPath set to Shader")
    check(item.property("changes") == 1, "renderPathChanged emitted once")
    QMetaObject.invokeMethod(item, "setPath", Q_ARG("QVariant", 2))
    check(item.property("changes") == 1, "same value does not notify")
    QMetaObject.invokeMethod(item, "setPath", Q_ARG("QVariant", 7))
    check(item.property("pathValue") == 2, "out-of-range value ignored")
    QMetaObject.invokeMethod(item, "setPath", Q_ARG("QVariant", -1))
    check(item.property("pathValue") == 2, "negative value ignored")
    check(item.property("changes") == 1, "ignored values do not notify")
    QMetaObject.invokeMethod(item, "setPath", Q_ARG("QVariant", 1))
    check(item.property("pathValue") == 1 and item.property("changes") == 2,
          "renderPath set to VideoProcessor")
    check(item.property("presentPath") == "", "presentPath is read-only state")

    item.deleteLater()
    del app
    if failures:
        print(f"{len(failures)} check(s) failed")
        return 1
    print("all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
