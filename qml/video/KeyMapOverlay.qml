import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

// 键位映射叠加层：只在「映射 = 编辑」时出现，圆点位置就是触摸落点。
// 从 VideoWindow.qml 搬出来（原第 341~563 行），只依赖 videoController 和窗口宽度，不碰父作用域。
Rectangle
{
    id: keyMapOverlay
    property int steerEditIndex: -1                                                         // 正在改键的摇杆下标，-1 表示没开
    property var steerEditItem: null
    anchors.fill: parent
    visible: videoController.mapMode === 2
    color: "#33000000"
    z: 5

    // 录制时由叠加层接键盘：VideoItem 在编辑模式下拿不到焦点，只能在这里收键
    focus: videoController.recording
    Keys.onPressed:
    {
        videoController.BindRecordedKey(event.key)
        event.accepted = true
    }

    Repeater
    {
        model: videoController.keyMapItems

        Rectangle
        {
            width: 34
            height: 34
            radius: 17
            color: "#cc2b4a6f"
            border.width: 1
            border.color: "#5aa9ff"

            // 位置用绑定算：窗口尺寸变化时圆点跟着走；拖动时在 onPressed 里断掉绑定
            x: modelData.x * keyMapOverlay.width - width / 2
            y: modelData.y * keyMapOverlay.height - height / 2

            Text
            {
                anchors.centerIn: parent
                text: modelData.type === 2 ? "◎" : (modelData.key.length > 0 ? modelData.key : "?")
                color: "#ffffff"
                font.pixelSize: 12
                font.bold: true
            }

            MouseArea
            {
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                drag.target: parent
                drag.minimumX: -parent.width / 2
                drag.maximumX: keyMapOverlay.width - parent.width / 2
                drag.minimumY: -parent.height / 2
                drag.maximumY: keyMapOverlay.height - parent.height / 2

                // 按下时把 x/y 的绑定断掉，否则拖动会被绑定值拉回原位
                onPressed:
                {
                    if (mouse.button === Qt.LeftButton)
                    {
                        parent.x = parent.x
                        parent.y = parent.y
                    }
                }

                // 松手才写回模型：拖动过程中写会触发 Repeater 重建，圆点会跳
                onReleased:
                {
                    const nx = Math.max(0, Math.min(1, (parent.x + parent.width / 2) / keyMapOverlay.width))
                    const ny = Math.max(0, Math.min(1, (parent.y + parent.height / 2) / keyMapOverlay.height))
                    videoController.MoveKeyMapItem(modelData.index, nx, ny)
                }

                onClicked:
                {
                    if (mouse.button === Qt.RightButton)
                    {
                        videoController.RemoveKeyMapItem(modelData.index)
                        keyMapOverlay.steerEditIndex = -1
                    }
                    else if (modelData.type !== 2)
                    {
                        videoController.BeginKeyRecord(modelData.index)
                    }
                }
            }
        }
    }

    // 新增键位：填键名 + 选类型，加在画面中心，之后拖到目标位置
    Rectangle
    {
        id: addPanel
        anchors.left: parent.left
        anchors.bottom: parent.bottom
        anchors.margins: 12
        width: 210
        height: 40
        radius: 6
        color: "#cc101820"
        border.width: 1
        border.color: "#2c323c"

        Row
        {
            anchors.fill: parent
            anchors.margins: 6
            spacing: 6

            ThemedField
            {
                id: newKeyField
                width: 54
                height: 28
                placeholderText: qsTr("键")
            }

            ThemedComboBox
            {
                id: newTypeBox
                width: 74
                height: 28
                model: [ qsTr("点按"), qsTr("按住"), qsTr("摇杆") ]
            }

            VideoToolButton
            {
                width: 54
                label: qsTr("添加")
                onClicked:
                {
                    if (newKeyField.text.length > 0)
                    {
                        videoController.AddKeyMapItem(newTypeBox.currentIndex, newKeyField.text, 0.5, 0.5, newKeyField.text)
                        newKeyField.text = ""
                    }
                }
            }
        }
    }

    Text
    {
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.margins: 12
        text: videoController.recording
            ? qsTr("请按下要绑定的键…（Esc 取消）")
            : qsTr("编辑模式：拖圆点调位置，右键删除，点圆点可重绑按键")
        color: "#9cc4ff"
        font.pixelSize: 12
    }

    // 摇杆改键：点一下摇杆圆点就弹出来，四个方向各填一个键
    Rectangle
    {
        id: steerPanel
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 12
        width: 230
        height: 76
        radius: 6
        color: "#cc101820"
        border.width: 1
        border.color: "#2c323c"
        visible: keyMapOverlay.steerEditIndex >= 0

        Column
        {
            anchors.fill: parent
            anchors.margins: 8
            spacing: 6

            Row
            {
                spacing: 6

                Repeater
                {
                    id: steerFields
                    model: [ { "hint": qsTr("上"), "id": "up" }, { "hint": qsTr("下"), "id": "down" },
                             { "hint": qsTr("左"), "id": "left" }, { "hint": qsTr("右"), "id": "right" } ]

                    ThemedField
                    {
                        width: 46
                        height: 26
                        placeholderText: modelData.hint
                    }
                }
            }

            Row
            {
                spacing: 6

                VideoToolButton
                {
                    width: 70
                    label: qsTr("保存")
                    onClicked:
                    {
                        const item = keyMapOverlay.steerEditItem
                        if (item)
                        {
                            videoController.SetSteerKeys(keyMapOverlay.steerEditIndex,
                                steerFields.itemAt(0).text, steerFields.itemAt(1).text,
                                steerFields.itemAt(2).text, steerFields.itemAt(3).text)
                        }
                        keyMapOverlay.steerEditIndex = -1
                    }
                }

                VideoToolButton
                {
                    width: 70
                    label: qsTr("取消")
                    onClicked: keyMapOverlay.steerEditIndex = -1
                }
            }
        }
    }
}
