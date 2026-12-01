import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 深色下拉框：把设置窗里五处手抄的样式收成一处。
// 用法和原生 ComboBox 一样（model / currentIndex / onActivated），
// 额外只约定一件事：宽度由调用方用 Layout.preferredWidth 给。
ComboBox
{
    id: control

    Layout.preferredHeight: 28
    font.pixelSize: 12

    ToolTip.visible: hovered

    // 自绘：默认样式是系统原生白底，和整套深色主题不搭
    background: Rectangle
    {
        radius: 6
        color: "#151920"
        border.width: 1
        border.color: control.activeFocus ? "#3f8fdd" : "#2c323c"
    }

    contentItem: Text
    {
        leftPadding: 8
        text: control.displayText
        color: "#d8dee9"
        font: control.font
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    indicator: Text
    {
        x: control.width - width - 8
        y: (control.height - height) / 2
        text: "▾"
        color: "#7c8698"
        font.pixelSize: 12
    }

    delegate: ItemDelegate
    {
        width: control.width
        height: 28
        highlighted: control.highlightedIndex === index

        contentItem: Text
        {
            leftPadding: 8
            text: modelData
            color: highlighted ? "#ffffff" : "#cdd4de"
            font: control.font
            verticalAlignment: Text.AlignVCenter
        }

        background: Rectangle
        {
            color: highlighted ? "#2a3442" : "transparent"
        }
    }

    popup: Popup
    {
        width: control.width
        y: control.height
        implicitHeight: contentItem.implicitHeight + 2
        padding: 1

        background: Rectangle
        {
            radius: 6
            color: "#1a1f27"
            border.width: 1
            border.color: "#2c323c"
        }

        contentItem: ListView
        {
            clip: true
            implicitHeight: contentHeight
            model: control.popup.visible ? control.delegateModel : null
            currentIndex: control.highlightedIndex
        }
    }
}
