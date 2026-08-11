import QtQuick
import Player 1.0

Rectangle {
    id: root
    color: "#111"

    property var sourceConfig: ({})
    property real playbackPosition: 0.0
    property real playbackDuration: -1.0
    property bool playbackSeekable: false

    VideoItem {
        id: video
        anchors.fill: parent
        anchors.margins: 12
        sourceConfig: root.sourceConfig
        audioActive: hasAudio

        onPlaybackPositionChanged: {
            root.playbackPosition = position
            root.playbackDuration = duration
            root.playbackSeekable = seekable
        }
        onAudioInfoChanged: {
            console.log("VideoItem audio:", hasAudio,
                        audioSampleRate, audioChannels)
        }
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
                                           + (root.playbackDuration > 0
                                              ? "  " + root.playbackPosition.toFixed(1)
                                                + " / " + root.playbackDuration.toFixed(1) + " s"
                                              : "")
                                           + (video.hasAudio
                                              ? "  audio " + video.audioSampleRate
                                                + "Hz/" + video.audioChannels + "ch"
                                              : "")
            case VideoItem.Ended:   return "Stream ended"
            case VideoItem.Error:   return "Error: " + video.errorString
            default:                return "Idle"
            }
        }
    }
}
