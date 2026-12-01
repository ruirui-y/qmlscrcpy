import QtQuick
import QtQuick.Window

// 投屏窗右侧那一列按钮：文字 + 选中态配色 + 悬停时把说明写进窗口的 hint + 点击回调。
// 从 VideoWindow.qml 的内联组件搬出来，工具栏和键位叠加层共用。
//
// 悬停说明不通过参数传：直接找所在窗口的 hint 属性（投屏窗有），省得每处都写一遍。
Rectangle
{
    id: button

    property string label: ""
    property string tip: ""                                                                     // 悬停时显示在标题栏的说明
    property bool active: false
    signal clicked()

    width: parent ? parent.width : 66
    height: 32
    radius: 3
    color: area.containsMouse ? "#2f2f2f" : (active ? "#2b4a6f" : "transparent")

    Text
    {
        anchors.centerIn: parent
        text: button.label
        color: button.active ? "#ffffff" : "#c8c8c8"
        font.pixelSize: 13
        font.bold: true
    }

    MouseArea
    {
        id: area
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor

        onClicked: button.clicked()

        // Window.window 拿到所在窗口；设置窗之类没有 hint 属性的地方也不会报错
        onEntered:
        {
            if (Window.window && Window.window.hint !== undefined)
            {
                Window.window.hint = button.tip
            }
        }

        onExited:
        {
            if (Window.window && Window.window.hint !== undefined)
            {
                Window.window.hint = ""
            }
        }
    }
}
