import QtQuick
import Player 1.0

Rectangle {
    color: "#111"

    VideoItem {
        id: video
        anchors.fill: parent
        anchors.margins: 24
        fillColor: "#2060a0"
    }

    Text {
        anchors.centerIn: parent
        color: "white"
        font.pixelSize: 18
        text: "VideoItem C++ đã nạp được: " + video.width.toFixed(0) + "x" + video.height.toFixed(0)
    }
}
