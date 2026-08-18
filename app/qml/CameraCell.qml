import QtQuick
import Player 1.0

/*
 * Một ô camera: video + overlay tên/trạng thái + nút đóng + click để phóng to.
 *
 * Cell KHÔNG tự biết vị trí của mình trong lưới — Grid.qml quyết định x/y/size.
 * Nhờ vậy toàn bộ hiệu ứng trượt khi thêm/bớt camera nằm gọn ở một chỗ.
 */
Rectangle {
    id: cell

    property string cameraName: ""
    property var    sourceConfig: ({})
    property bool   hardwareDecode: false
    property bool   performanceLog: false
    property bool   zoomed: false
    property bool   focused: false
    readonly property bool hasAudio: video.hasAudio
    readonly property bool audioActive: video.audioActive
    readonly property int  audioVolume: video.volume
    readonly property var  playerInstanceId: video.playerInstanceId
    readonly property var  sourceGeneration: video.sourceGeneration
    property real   playbackPosition: 0.0
    property real   playbackDuration: -1.0
    property bool   playbackSeekable: false

    signal closeRequested()
    signal zoomToggled()
    signal focusRequested()

    function setAudioActive(active) { video.audioActive = active }
    function setAudioVolume(value) { video.volume = value }

    color: "#000"
    border.width: focused ? 3 : 1
    border.color: focused ? "#f4b942" : (zoomed ? "#4a9" : "#333")

    VideoItem {
        id: video
        anchors.fill: parent
        anchors.margins: 1
        performanceLog: cell.performanceLog
        sourceConfig: cell.sourceConfig
        maxRenderFps: 30

        onStateChanged: function(newState) {
            console.log("VideoItem stateChanged:", cell.cameraName,
                        newState, errorString)
        }
        onDecodeBackendChanged: {
            console.log("VideoItem decode backend:", cell.cameraName,
                        decodeBackend, fallbackReason)
        }
        onPlaybackPositionChanged: {
            cell.playbackPosition = position
            cell.playbackDuration = duration
            cell.playbackSeekable = seekable
        }
        onAudioInfoChanged: {
            console.log("VideoItem audio:", cell.cameraName, hasAudio,
                        audioSampleRate, audioChannels)
            if (cell.focused)
                cell.focusRequested()
        }
        onAudioActiveChanged: if (cell.focused) cell.focusRequested()
        onVolumeChanged: if (cell.focused) cell.focusRequested()
    }

    MouseArea {
        anchors.fill: parent
        onClicked: cell.focusRequested()
        onDoubleClicked: cell.zoomToggled()
    }

    // Nền mờ để chữ đọc được trên mọi nội dung video.
    Rectangle {
        anchors.fill: label
        anchors.margins: -4
        color: "#000"
        opacity: 0.55
        radius: 2
    }

    Text {
        id: label
        anchors { left: parent.left; top: parent.top; margins: 8 }
        color: "#eee"
        font.pixelSize: 11
        text: {
            switch (video.state) {
            case VideoItem.Opening: return cell.cameraName + " — đang kết nối…"
            case VideoItem.Playing: return cell.cameraName + "  " +
                                           video.sourceWidth + "x" + video.sourceHeight +
                                           "  [" + video.decodeBackend + "]" +
                                           "  P#" + video.playerInstanceId +
                                           " G#" + video.sourceGeneration +
                                           (cell.playbackDuration > 0
                                            ? "  " + cell.playbackPosition.toFixed(1) +
                                              " / " + cell.playbackDuration.toFixed(1) + " s"
                                            : "")
            case VideoItem.Ended:   return cell.cameraName + " — hết luồng" +
                                           "  P#" + video.playerInstanceId +
                                           " G#" + video.sourceGeneration
            case VideoItem.Error:   return cell.cameraName + " — MẤT TÍN HIỆU" +
                                           "  P#" + video.playerInstanceId +
                                           " G#" + video.sourceGeneration
            default:                return cell.cameraName
            }
        }
    }

    /* Khai báo SAU MouseArea phóng to nên nằm trên nó: click vào nút đóng thì
     * không kích hoạt phóng to. */
    Rectangle {
        anchors { right: parent.right; top: parent.top; margins: 4 }
        width: 18
        height: 18
        radius: 2
        color: closeArea.containsMouse ? "#c33" : "#000"
        opacity: closeArea.containsMouse ? 0.9 : 0.5

        Text {
            anchors.centerIn: parent
            text: "✕"
            color: "#eee"
            font.pixelSize: 11
        }

        MouseArea {
            id: closeArea
            anchors.fill: parent
            hoverEnabled: true
            onClicked: cell.closeRequested()
        }
    }
}
