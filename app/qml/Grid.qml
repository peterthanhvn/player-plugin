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
        cameras.remove(index)
    }

    function clearAll() {
        root.zoomedIndex = -1
        cameras.clear()
    }

    Connections {
        target: bridge
        function onCamerasDropped(list) { root.addCameras(list) }
        function onClearRequested()     { root.clearAll() }
    }

    Text {
        anchors.centerIn: parent
        visible: root.count === 0
        color: "#666"
        font.pixelSize: 15
        text: "Kéo camera từ danh sách bên trái vào đây"
    }

    Repeater {
        model: cameras

        CameraCell {
            cameraName: model.name
            hardwareDecode: model.hardwareDecode
            performanceLog: model.performanceLog
            sourceConfig: model.sourceConfig
            zoomed: root.zoomedIndex === index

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
