import QtQuick

/*
 * Lưới camera tự co giãn: cols = ceil(sqrt(N)).
 *
 * Mỗi cell tự tính x/y/width/height từ index của nó và có Behavior trên cả bốn,
 * nên thêm hay bớt camera là mọi ô TRƯỢT về chỗ mới thay vì nhảy giật. Đây chính
 * là thứ QML cho không mà QGridLayout không có.
 */
Rectangle {
    id: root
    color: "#111"

    property int  maxRenderFps: 20
    property int  zoomedIndex: -1
    property int  focusedIndex: -1
    property bool audioEnabledByUser: true
    property bool dragHighlight: false

    readonly property int count: cameras.count
    readonly property int cols: Math.max(1, Math.ceil(Math.sqrt(count)))
    readonly property int rows: Math.max(1, Math.ceil(count / cols))
    readonly property real cellW: width / cols
    readonly property real cellH: height / rows

    ListModel { id: cameras }

    /* Nhận danh sách [{name, url}], nối vào cuối.
     *
     * Cho phép TRÙNG: cùng một camera thả nhiều lần thì mỗi ô là một Player
     * riêng — hữu ích khi muốn vừa xem ô nhỏ vừa xem ô phóng to. */
    function addCameras(list) {
        for (var i = 0; i < list.length; ++i)
            cameras.append({
                name: list[i].name,
                sourceConfig: list[i].sourceConfig,
                hardwareDecode: list[i].hardwareDecode === true,
                performanceLog: list[i].performanceLog === true
            })
    }

    function removeCamera(index) {
        if (index < 0 || index >= cameras.count)
            return
        if (root.zoomedIndex === index)
            root.zoomedIndex = -1
        else if (root.zoomedIndex > index)
            root.zoomedIndex -= 1   // các ô sau dồn lên, chỉ số phóng to trôi theo
        if (root.focusedIndex === index)
            root.focusedIndex = -1
        else if (root.focusedIndex > index)
            root.focusedIndex -= 1
        cameras.remove(index)
        publishFocusedAudio()
    }

    function clearAll() {
        root.zoomedIndex = -1
        root.focusedIndex = -1
        cameras.clear()
        publishFocusedAudio()
    }

    function focusedCell() {
        return root.focusedIndex >= 0 ? cells.itemAt(root.focusedIndex) : null
    }

    function publishFocusedAudio() {
        var cell = focusedCell()
        bridge.focusedAudioChanged(
            cell ? cell.hasAudio : false,
            cell ? cell.audioActive : false,
            cell ? cell.audioVolume : 0,
            cell ? cell.cameraName : "")
    }

    function focusCamera(index) {
        var previous = focusedCell()
        if (previous && root.focusedIndex !== index && previous.audioActive)
            previous.setAudioActive(false)
        root.focusedIndex = index
        var cell = focusedCell()
        if (cell && cell.hasAudio && root.audioEnabledByUser && !cell.audioActive)
            cell.setAudioActive(true)
        publishFocusedAudio()
    }

    Connections {
        target: bridge
        function onCamerasDropped(list) { root.addCameras(list) }
        function onClearRequested()     { root.clearAll() }
        function onSetFocusedAudioActive(active) {
            root.audioEnabledByUser = active
            var cell = root.focusedCell()
            if (cell && cell.hasAudio) {
                cell.setAudioActive(active)
                root.publishFocusedAudio()
            }
        }
        function onSetFocusedVolume(volume) {
            var cell = root.focusedCell()
            if (cell && cell.hasAudio) {
                cell.setAudioVolume(volume)
                root.publishFocusedAudio()
            }
        }
        function onSwitchFocusedSource(name, config) {
            if (root.focusedIndex < 0 || root.focusedIndex >= cameras.count)
                return
            /* setProperty giữ nguyên delegate/CameraCell/VideoItem; chỉ binding
             * sourceConfig đổi. Đây chính là kịch bản kiểm tra Player persistent. */
            cameras.setProperty(root.focusedIndex, "name", name)
            cameras.setProperty(root.focusedIndex, "sourceConfig", config)
        }
        function onSeekFocusedRelative(offsetSeconds) {
            var cell = root.focusedCell()
            if (!cell || !cell.playbackSeekable)
                return
            var current = cameras.get(root.focusedIndex).sourceConfig
            var next = ({})
            for (var key in current)
                next[key] = current[key]
            next.seekTime = Math.max(0, cell.playbackPosition + offsetSeconds)
            /* URL/pipeline giữ nguyên: PlayerHandle phải đi fast path và core
             * player_open sẽ chuyển thành player_seek. */
            cameras.setProperty(root.focusedIndex, "sourceConfig", next)
        }
        function onReopenFocusedSource() {
            var cell = root.focusedCell()
            if (!cell)
                return
            var current = cameras.get(root.focusedIndex).sourceConfig
            var next = ({})
            for (var key in current)
                next[key] = current[key]
            if (cell.playbackSeekable)
                next.seekTime = cell.playbackPosition
            /* Trường diagnostic bị VideoItem bỏ qua nhưng làm QVariantMap đổi,
             * nhờ đó test được duplicate-URL fast path trên chính delegate. */
            next._runtimeRequestNonce = Date.now()
            cameras.setProperty(root.focusedIndex, "sourceConfig", next)
        }
    }

    Text {
        anchors.centerIn: parent
        visible: root.count === 0
        color: "#666"
        font.pixelSize: 15
        text: "Kéo camera từ danh sách bên trái vào đây"
    }

    Repeater {
        id: cells
        model: cameras

        CameraCell {
            cameraName: model.name
            hardwareDecode: model.hardwareDecode
            performanceLog: model.performanceLog
            sourceConfig: model.sourceConfig
            zoomed: root.zoomedIndex === index
            focused: root.focusedIndex === index

            // Ô đang phóng to chiếm toàn khung và nằm trên cùng.
            z:      zoomed ? 1 : 0
            x:      zoomed ? 0 : (index % root.cols) * root.cellW
            y:      zoomed ? 0 : Math.floor(index / root.cols) * root.cellH
            width:  zoomed ? root.width  : root.cellW
            height: zoomed ? root.height : root.cellH

            Behavior on x      { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }
            Behavior on y      { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }
            Behavior on width  { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }
            Behavior on height { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }

            onCloseRequested: root.removeCamera(index)
            onZoomToggled: root.zoomedIndex = (root.zoomedIndex === index ? -1 : index)
            onFocusRequested: root.focusCamera(index)
        }
    }

    // Viền sáng khi đang kéo camera vào — Python bật/tắt qua dragHighlight.
    Rectangle {
        anchors.fill: parent
        visible: root.dragHighlight
        color: "transparent"
        border { width: 3; color: "#4a9" }
    }
}
