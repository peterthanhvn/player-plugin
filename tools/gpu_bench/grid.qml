import QtQuick
import Player 1.0

// N VideoItems in a near-square grid filling the window. Context properties
// come from bench.py: benchN, benchUrl, benchDecodeMode, benchMaxFps,
// benchRenderPath (0 Auto, 1 VideoProcessor, 2 Shader). addCells(k) appends k
// cells without recreating the existing ones (ListModel, not an int model).
Rectangle {
    id: root
    width: 1600; height: 1000
    color: "black"
    property int n: cellModel.count
    // Lay out for max(n, benchSlots) cells so that adding cells keeps cell size.
    property int slots: Math.max(n, benchSlots)
    property int cols: Math.ceil(Math.sqrt(slots))
    property int rows: Math.ceil(slots / cols)
    property var stats: ({})
    // Per-cell count of playbackPositionChanged: VideoItem emits it from the
    // render tick when the frame it acquired (updatePaintNode) is new, so it
    // approximates "frames acquired by the renderer" (at most one per tick).
    property var acquired: ({})
    ListModel { id: cellModel }
    Component.onCompleted: addCells(benchN)
    function addCells(k) { for (var i = 0; i < k; ++i) cellModel.append({}); }
    function cell(i) { return rep.itemAt(i); }
    function collect() {
        var out = [];
        for (var i = 0; i < rep.count; ++i) {
            var it = rep.itemAt(i);
            out.push({idx: i, stats: stats[i] || null, decodeBackend: it.decodeBackend,
                      fallbackReason: it.fallbackReason, state: it.state, error: it.errorString,
                      renderPath: it.renderPath, presentPath: it.presentPath,
                      presentFallbackReason: it.presentFallbackReason,
                      acquired: acquired[i] || 0, position: it.position,
                      cell_px: [Math.round(it.width), Math.round(it.height)]});
        }
        return out;
    }
    Grid {
        anchors.fill: parent
        columns: root.cols
        Repeater {
            id: rep
            model: cellModel
            VideoItem {
                width: root.width / root.cols
                height: root.height / root.rows
                maxRenderFps: benchMaxFps
                renderPath: benchRenderPath
                statsEnabled: true
                statsIntervalMs: 1000
                sourceConfig: ({ url: benchUrl, seekTime: 0.0, source: 1, urlSource: 0,
                                 decodeMode: benchDecodeMode, softwareCodecThreadCount: 1 })
                onStatsUpdated: function(s) { var m = root.stats; m[index] = s; root.stats = m; }
                onPlaybackPositionChanged: { var a = root.acquired; a[index] = (a[index] || 0) + 1; }
            }
        }
    }
}
