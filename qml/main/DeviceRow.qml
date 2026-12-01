import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import "../components"

// 主窗的设备操作行：串号输入 + 设备菜单 + 刷新 / 连接 / 断开，外加它自己的下拉菜单。
// 从 MainWindow.qml 搬出来（原 612~693 行 + 164~263 行的设备 Popup）。
// 下拉菜单的定位要相对窗口内容区，所以用 Window.window 取当前窗口。
ColumnLayout
{
    id: deviceRow

    Layout.fillWidth: true
    spacing: 0

    Rectangle
    {
        Layout.fillWidth: true
        implicitHeight: 58
        radius: 10
        color: "#1b1f26"
        border.width: 1
        border.color: "#262c36"

        RowLayout
        {
            anchors.fill: parent
            anchors.margins: 12
            spacing: 8

            ThemedField
            {
                id: serialField

                Layout.fillWidth: true
                Layout.minimumWidth: 140
                Layout.preferredHeight: 34
                placeholderText: qsTr("设备序列号 / IP:端口")
                text: deviceController.proposedSerial
                font.pixelSize: 13
                verticalAlignment: TextInput.AlignVCenter
                placeholderTextColor: "#6b7280"
            }

            // 设备菜单开关
            Rectangle
            {
                Layout.preferredWidth: 28
                Layout.preferredHeight: 34
                radius: 6
                color: menuArea.containsMouse ? "#2e343e" : "#242932"
                border.width: 1
                border.color: "#333945"

                Text
                {
                    anchors.centerIn: parent
                    text: "▾"
                    color: "#cdd4de"
                    font.pixelSize: 14
                }

                MouseArea
                {
                    id: menuArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked:
                    {
                        devicePopup.x = serialField.mapToItem(Window.window.contentItem, 0, 0).x
                        devicePopup.y = serialField.mapToItem(Window.window.contentItem, 0, 0).y + 40
                        devicePopup.open()
                    }
                }
            }

            ActionButton
            {
                label: qsTr("刷新")
                onClicked: deviceController.RefreshDevices()
            }

            ActionButton
            {
                label: qsTr("连接")
                primary: true
                onClicked: deviceController.Connect(serialField.text)
            }

            ActionButton
            {
                label: qsTr("断开")
                onClicked: deviceController.Disconnect()
            }
        }
    }

    Popup
    {
        id: devicePopup

        width: 300
        padding: 6
        x: 0
        y: 0
        modal: false
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        background: Rectangle
        {
            radius: 8
            color: "#1b1f26"
            border.width: 1
            border.color: "#2c323c"
        }

        contentItem: Column
        {
            spacing: 2

            Repeater
            {
                model: deviceController.deviceLabels

                delegate: Rectangle
                {
                    width: parent.width
                    height: 30
                    radius: 4
                    color: itemArea.containsMouse ? "#2c313a" : "transparent"

                    Text
                    {
                        anchors.left: parent.left
                        anchors.leftMargin: 10
                        anchors.verticalCenter: parent.verticalCenter
                        text: modelData
                        color: "#d8dee9"
                        font.pixelSize: 13
                    }

                    MouseArea
                    {
                        id: itemArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked:
                        {
                            // 只把地址填进输入框，连不连由用户点「连接」决定
                            devicePopup.close()
                            serialField.text = deviceController.devices[index]
                        }
                    }
                }
            }

            Rectangle
            {
                width: parent.width
                height: 1
                color: "#2c323c"
                visible: deviceController.deviceLabels.length > 0
            }

            Rectangle
            {
                width: parent.width
                height: 30
                radius: 4
                color: wifiArea.containsMouse ? "#2c313a" : "transparent"

                Text
                {
                    anchors.left: parent.left
                    anchors.leftMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("用 USB 设备开无线调试")
                    color: "#8fb8ff"
                    font.pixelSize: 13
                }

                MouseArea
                {
                    id: wifiArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked:
                    {
                        devicePopup.close()
                        deviceController.EnableWifi()
                    }
                }
            }
        }
    }
}
