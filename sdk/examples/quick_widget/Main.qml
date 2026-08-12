import QtQuick
import Player 1.0

Rectangle {
    width: 960
    height: 540
    color: "#111"

    VideoItem {
        id: video
        anchors.fill: parent
        sourceConfig: ({
            // Replace with a live RTSP URL. Empty URL verifies plugin loading.
            url: "",
            seekTime: 0.0,
            source: 1,
            urlSource: 0,
            decodeMode: "AUTO",
            softwareDecodeBudgetUnits: 32,
            hardwareDecodeBudgetMPixelsPerSecond: 1000,
            softwareCodecThreadCount: 1
        })
    }

    Text {
        anchors.centerIn: parent
        color: "white"
        text: video.state === VideoItem.Error
              ? video.errorString
              : "Player plugin loaded — set sourceConfig.url to play"
    }
}
