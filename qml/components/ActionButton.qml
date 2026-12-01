import QtQuick

// 主窗的操作按钮：文字 + 主次两种配色 + 禁用态变淡。
// 从 MainWindow.qml 的内联 component 搬出来（原 117~161 行）。
Rectangle
{
    id: button

    property string label: ""
    property bool primary: false
    signal clicked()

    implicitWidth: 72
    implicitHeight: 34
    radius: 6
    opacity: enabled ? 1.0 : 0.5
    color:
    {
        if (!enabled)
        {
            return "#23262d"
        }
        if (area.containsMouse)
        {
            return primary ? "#5aa9ff" : "#2e343e"
        }
        return primary ? "#3f8fdd" : "#242932"
    }
    border.width: 1
    border.color: primary ? "#4f9ae8" : "#333945"

    Text
    {
        anchors.centerIn: parent
        text: button.label
        color: button.primary ? "#ffffff" : "#cdd4de"
        font.pixelSize: 13
    }

    MouseArea
    {
        id: area
        anchors.fill: parent
        hoverEnabled: true
        enabled: button.enabled
        cursorShape: Qt.PointingHandCursor
        onClicked: button.clicked()
    }
}
