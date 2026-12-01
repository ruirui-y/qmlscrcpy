import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

// 设置窗的「快捷键」一段：五行按键输入 + 保存按钮。
// 从 SettingsWindow.qml 搬出来（原 574~651 行）。读的值来自 deviceController，写也直接写回去，
// 不需要父窗口转一手。
ColumnLayout
{
    id: shortcutSection

    Layout.fillWidth: true
    spacing: 12

    // 一行：左边名字，右边输入框；外部用 fieldText 读写
    component ShortcutRow: RowLayout
    {
        id: shortcutRow

        property string label: ""
        property string value: ""
        property alias fieldText: field.text

        Layout.fillWidth: true
        spacing: 8

        Text
        {
            Layout.preferredWidth: 80
            text: shortcutRow.label
            color: "#cdd4de"
            font.pixelSize: 12
        }

        ThemedField
        {
            id: field

            Layout.fillWidth: true
            text: shortcutRow.value
            placeholderText: qsTr("留空表示禁用")
        }
    }

    SectionTitle
    {
        text: qsTr("快捷键（留空表示禁用；老板键是全局热键）")
    }

    ShortcutRow
    {
        id: backRow
        label: qsTr("返回")
        value: deviceController.shortcutBack
    }

    ShortcutRow
    {
        id: homeRow
        label: qsTr("回桌面")
        value: deviceController.shortcutHome
    }

    ShortcutRow
    {
        id: screenshotRow
        label: qsTr("截图")
        value: deviceController.shortcutScreenshot
    }

    ShortcutRow
    {
        id: fullscreenRow
        label: qsTr("全屏")
        value: deviceController.shortcutFullscreen
    }

    ShortcutRow
    {
        id: bossKeyRow
        label: qsTr("老板键")
        value: deviceController.bossKey
    }

    RowLayout
    {
        Layout.fillWidth: true
        spacing: 8

        Item
        {
            Layout.fillWidth: true
        }

        Rectangle
        {
            Layout.preferredWidth: 96
            Layout.preferredHeight: 28
            radius: 6
            color: saveKeysArea.containsMouse ? "#5aa9ff" : "#3f8fdd"

            Text
            {
                anchors.centerIn: parent
                text: qsTr("保存快捷键")
                color: "#ffffff"
                font.pixelSize: 12
            }

            MouseArea
            {
                id: saveKeysArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked:
                {
                    deviceController.SetShortcut("back", backRow.fieldText)
                    deviceController.SetShortcut("home", homeRow.fieldText)
                    deviceController.SetShortcut("screenshot", screenshotRow.fieldText)
                    deviceController.SetShortcut("fullscreen", fullscreenRow.fieldText)
                    deviceController.SetBossKey(bossKeyRow.fieldText)
                }
            }
        }
    }
}
