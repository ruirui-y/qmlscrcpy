import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

// 设置窗的「其他」一段：命令行开关 + 恢复默认配置 + 一句说明。
// 从 SettingsWindow.qml 搬出来（原 661~816 行）。
ColumnLayout
{
    id: otherSection

    Layout.fillWidth: true
    spacing: 12

    Rectangle
    {
        Layout.fillWidth: true
        height: 1
        color: "#262c36"
    }

    SectionTitle
    {
        text: qsTr("其他")
    }

    RowLayout
    {
        Layout.fillWidth: true
        spacing: 8

        Rectangle
        {
            Layout.preferredWidth: 110
            Layout.preferredHeight: 28
            radius: 6
            color: consoleArea.containsMouse ? "#2e343e" : "#242932"
            border.width: 1
            border.color: "#333945"

            Text
            {
                anchors.centerIn: parent
                text: deviceController.showConsole ? qsTr("命令行：开") : qsTr("命令行：关")
                color: "#cdd4de"
                font.pixelSize: 12
            }

            MouseArea
            {
                id: consoleArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: deviceController.SetShowConsole(!deviceController.showConsole)
            }
        }

        Rectangle
        {
            Layout.preferredWidth: 120
            Layout.preferredHeight: 28
            radius: 6
            color: resetArea.containsMouse ? "#3a2b2b" : "#242932"
            border.width: 1
            border.color: "#4a3434"

            Text
            {
                anchors.centerIn: parent
                text: qsTr("恢复默认配置")
                color: "#e0b4b4"
                font.pixelSize: 12
            }

            MouseArea
            {
                id: resetArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: deviceController.ResetAllConfig()
            }
        }

        Item
        {
            Layout.fillWidth: true
        }
    }

    Text
    {
        Layout.fillWidth: true
        text: qsTr("恢复默认配置会清空窗口位置、上次设备、画质、快捷键，重启后生效。")
        color: "#6b7280"
        font.pixelSize: 10
        wrapMode: Text.WordWrap
    }
}
