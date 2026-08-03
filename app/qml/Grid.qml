import QtQuick
import Player 1.0

/*
 * Lưới tối giản, chỉ để đo mật độ. Lưới đầy đủ có TreeView và kéo thả nằm ở
 * Plan 3.
 */
Rectangle {
    id: root
    color: "#111"

    property var urls: []
    property int maxRenderFps: 20

    readonly property int cols: Math.max(1, Math.ceil(Math.sqrt(urls.length)))
    readonly property int rows: Math.max(1, Math.ceil(urls.length / cols))

    Repeater {
        model: root.urls

        Rectangle {
            color: "#000"
            border { width: 1; color: "#333" }

            width:  root.width  / root.cols
            height: root.height / root.rows
            x: (index % root.cols) * width
            y: Math.floor(index / root.cols) * height

            VideoItem {
                id: video
                anchors.fill: parent
                anchors.margins: 1
                url: modelData
                maxRenderFps: root.maxRenderFps
            }

            Text {
                anchors { left: parent.left; top: parent.top; margins: 4 }
                color: "#bbb"
                font.pixelSize: 11
                text: "#" + (index + 1) + "  " +
                      (video.state === VideoItem.Playing
                           ? video.sourceWidth + "x" + video.sourceHeight
                           : video.state === VideoItem.Error ? "NO SIGNAL"
                           : video.state === VideoItem.Ended ? "ended" : "…")
            }
        }
    }
}
