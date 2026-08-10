import QtQuick
import Player 1.0

Rectangle {
    id: root
    color: "#111"

    property var sourceConfig: ({})

    VideoItem {
        id: video
        anchors.fill: parent
        anchors.margins: 12
        sourceConfig: root.sourceConfig
    }

    Text {
        anchors { left: parent.left; top: parent.top; margins: 20 }
        color: "#ddd"
        font.pixelSize: 14
        text: {
            switch (video.state) {
            case VideoItem.Opening: return "Connecting…"
            case VideoItem.Playing: return video.sourceWidth + "x" + video.sourceHeight
                                           + " @ " + video.fps.toFixed(1) + " fps"
            case VideoItem.Ended:   return "Stream ended"
            case VideoItem.Error:   return "Error: " + video.errorString
            default:                return "Idle"
            }
        }
    }
}
