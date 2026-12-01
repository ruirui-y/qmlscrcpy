import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 投屏窗的标题栏：拖动窗口 + 标题文字 + 最小化 / 关闭两个按钮。
// 从 VideoWindow.qml 搬出来（原 84~214 行）。只做"用户手势"，不碰业务：
// 关闭要不要断开连接由外面决定，这里只发 closeRequested。
Rectangle
{
    id: titleBar

    property string title: qsTr("未连接")                                                         // 标题文字，由外面算好传进来

    signal minimizeRequested()
    signal closeRequested()

    Layout.fillWidth: true
    Layout.preferredHeight: 30
    color: "#1c1c1c"

    // 拖动：按屏幕绝对坐标算位移，窗口自己移动不会污染计算
    MouseArea
    {
        id: dragArea

        anchors.fill: parent
        cursorShape: Qt.SizeAllCursor
        property point pressGlobal
        property point pressWindow

        onPressed: (mouse) =>
        {
            pressGlobal = dragArea.mapToGlobal(mouse.x, mouse.y)
            pressWindow = Qt.point(Window.window.x, Window.window.y)
        }

        onPositionChanged: (mouse) =>
        {
            if (!pressed)
            {
                return
            }
            const current = dragArea.mapToGlobal(mouse.x, mouse.y)
            Window.window.x = pressWindow.x + (current.x - pressGlobal.x)
            Window.window.y = pressWindow.y + (current.y - pressGlobal.y)
        }
    }

    Label
    {
        anchors.left: parent.left
        anchors.leftMargin: 22                                                                  // 让开左上角那个缩放把手
        anchors.right: windowButtons.left
        anchors.rightMargin: 6
        anchors.verticalCenter: parent.verticalCenter
        elide: Text.ElideRight
        text: titleBar.title
        color: "#d0d6de"
        font.pixelSize: 14
        font.bold: true
    }

    Row
    {
        id: windowButtons

        anchors.right: parent.right
        anchors.rightMargin: 6
        anchors.verticalCenter: parent.verticalCenter
        spacing: 4

        // 最小化
        Rectangle
        {
            width: 22
            height: 20
            color: minimizeArea.containsMouse ? "#333333" : "transparent"

            Text
            {
                anchors.centerIn: parent
                text: "—"
                color: "#c8c8c8"
                font.pixelSize: 12
            }

            MouseArea
            {
                id: minimizeArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: titleBar.minimizeRequested()
            }
        }

        // 关闭
        Rectangle
        {
            width: 22
            height: 20
            color: closeArea.containsMouse ? "#8c2b2b" : "transparent"

            Text
            {
                anchors.centerIn: parent
                text: "✕"
                color: "#c8c8c8"
                font.pixelSize: 12
            }

            MouseArea
            {
                id: closeArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: titleBar.closeRequested()
            }
        }
    }
}
