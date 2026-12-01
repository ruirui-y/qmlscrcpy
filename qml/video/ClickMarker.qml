import QtQuick

// 点击落点标记：鼠标按下时在落点闪一个黄圈，旁边显示换算出的设备坐标。
// 用途是肉眼核对"我点的位置"和"手机上反应的位置"，长时间使用后如果对不上，一看便知。
//
// 用法：外面把画布（VideoSurface）通过 surface 传进来，组件自己接它的 SigClicked。
Item
{
    id: clickMark

    property var surface: null                                                                  // 由外部赋值：带 SigClicked 信号的画布

    width: 150
    height: 52
    visible: false
    opacity: 1
    z: 4

    function flash(px, py, devX, devY)
    {
        x = px - 24
        y = py - 24
        clickLabel.text = devX + "," + devY
        visible = true
        opacity = 1
        clickFade.restart()
    }

    Rectangle
    {
        width: 48
        height: 48
        radius: 24
        color: "#66ffd24a"
        border.width: 3
        border.color: "#ffd24a"
    }

    Text
    {
        id: clickLabel
        x: 54
        anchors.verticalCenter: parent.verticalCenter
        color: "#ffd24a"
        font.pixelSize: 11
        style: Text.Outline
        styleColor: "#000000"
    }

    SequentialAnimation
    {
        id: clickFade
        running: false

        PauseAnimation
        {
            duration: 700
        }

        NumberAnimation
        {
            target: clickMark
            property: "opacity"
            to: 0
            duration: 400
        }

        onStopped: clickMark.visible = false
    }

    // 用 JS 的 connect 显式接信号：C++ 信号在 Connections 里按名字匹配不上（Qt 6 的限制）
    Component.onCompleted:
    {
        if (surface !== null)
        {
            surface.SigClicked.connect(function(x, y, devX, devY)
            {
                clickMark.flash(x, y, devX, devY)
            })
        }
    }
}
