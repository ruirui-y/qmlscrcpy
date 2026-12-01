import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 深色输入框：设置窗和主窗里七处手抄的样式收成一处。
// 用法和原生 TextField 一样（text / placeholderText / validator / onEditingFinished），
// 宽度由调用方用 Layout.preferredWidth 给；高度、字号、边框都在这里统一。
TextField
{
    id: control

    Layout.preferredHeight: 28
    font.pixelSize: 12
    leftPadding: 8
    color: enabled ? "#d8dee9" : "#5c6675"
    selectByMouse: true

    background: Rectangle
    {
        radius: 6
        color: "#151920"
        border.width: 1
        border.color: control.activeFocus ? "#3f8fdd" : "#2c323c"
    }
}
