import QtQuick
import Player 1.0

// Grid of VideoItems for the capacity test. main.py drives it:
// setSources(list) / addCells(k) / removeCells(k) / collect().
// Context properties from main.py: capMaxFps, capDecodeMode.
Rectangle {
    id: root
    color: "black"
    property int n: cellModel.count
    property int cols: Math.max(1, Math.ceil(Math.sqrt(n)))
    property int rows: Math.max(1, Math.ceil(n / cols))
    property var sources: []
    property bool showOverlay: true
    property var stats: ({})

    ListModel { id: cellModel }

    function setSources(list) { sources = list; }
    function addCells(k) {
        for (var i = 0; i < k; ++i)
            cellModel.append({ url: sources.length ? sources[cellModel.count % sources.length] : "" });
    }
    function removeCells(k) {
        for (var i = 0; i < k && cellModel.count > 0; ++i) {
            var m = root.stats; delete m[cellModel.count - 1]; root.stats = m;
            cellModel.remove(cellModel.count - 1);
        }
    }
    function collect() {
        var out = [];
        for (var i = 0; i < rep.count; ++i) {
            var it = rep.itemAt(i);
            if (!it) continue;
            out.push({ idx: i, stats: stats[i] || null, state: it.state, error: it.errorString,
                       decodeBackend: it.decodeBackend, presentPath: it.presentPath,
                       fallbackReason: it.fallbackReason,
                       cellW: Math.round(it.width), cellH: Math.round(it.height) });
        }
        return out;
    }

    Grid {
        id: grid
        anchors.fill: parent
        columns: root.cols
        Repeater {
            id: rep
            model: cellModel
            Item {
                width: grid.width / root.cols
                height: grid.height / root.rows
                property alias state: video.state
                property alias errorString: video.errorString
                property alias decodeBackend: video.decodeBackend
                property alias presentPath: video.presentPath
                property alias fallbackReason: video.fallbackReason

                VideoItem {
                    id: video
                    anchors.fill: parent
                    anchors.margins: 1
                    maxRenderFps: capMaxFps
                    statsEnabled: true
                    statsIntervalMs: 1000
                    sourceConfig: ({ url: model.url, seekTime: 0.0, source: 1, urlSource: 0,
                                     decodeMode: capDecodeMode, softwareCodecThreadCount: 1 })
                    onStatsUpdated: function(s) { var m = root.stats; m[index] = s; root.stats = m; }
                }
                Rectangle {
                    visible: root.showOverlay
                    anchors.left: parent.left; anchors.top: parent.top; anchors.margins: 3
                    color: "#a0000000"; radius: 2
                    width: label.implicitWidth + 8; height: label.implicitHeight + 4
                    Text {
                        id: label
                        anchors.centerIn: parent
                        font.pixelSize: 11; font.family: "Consolas"
                        property var s: root.stats[index] || ({})
                        property real fps: s.video_display_fps || 0
                        color: fps >= 27 ? "#7CFC00" : (fps >= 20 ? "#FFD700" : "#FF5050")
                        text: "#" + index + " " + (s.decode_backend || "-") + " "
                              + (video.presentPath || "") + " " + fps.toFixed(1) + " fps"
                    }
                }
            }
        }
    }
}
