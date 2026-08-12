import QtQuick
import QtQuick.Window
import Player 1.0

Window {
    width: 960
    height: 540
    visible: true
    color: "#111"
    title: "Player QML plugin example"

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
