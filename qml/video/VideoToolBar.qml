import QtQuick
import QtQuick.Controls

// 投屏窗右侧的工具栏：拖动条 + 可滚动按钮列。
// 从 VideoWindow.qml 搬出来（原 258~553 行的整个 Rectangle）。
// 窗口级的两个状态（息屏、置顶）通过 Window.window 直接读写，不走参数传递。
Rectangle
{
    id: toolBar

    color: "#1c1c1c"

    signal resetRequested()                                                                     // 复位窗口尺寸：具体怎么复位由投屏窗决定

    // 按钮之间的空地也能拖窗口（按钮自己的 MouseArea 会先吃掉点击）
    MouseArea
    {
        id: toolBarDragArea

        anchors.fill: parent
        cursorShape: Qt.SizeAllCursor
        property point pressGlobal
        property point pressWindow

        onPressed: (mouse) =>
        {
            pressGlobal = toolBarDragArea.mapToGlobal(mouse.x, mouse.y)
            pressWindow = Qt.point(Window.window.x, Window.window.y)
        }

        onPositionChanged: (mouse) =>
        {
            if (!pressed)
            {
                return
            }
            const current = toolBarDragArea.mapToGlobal(mouse.x, mouse.y)
            Window.window.x = pressWindow.x + (current.x - pressGlobal.x)
            Window.window.y = pressWindow.y + (current.y - pressGlobal.y)
        }

        // 滚轮滚动侧边栏：Flickable 的 interactive 关了，滚动只能自己算
        onWheel: (wheel) =>
        {
            const max_y = Math.max(0, toolFlick.contentHeight - toolFlick.height)
            toolFlick.contentY = Math.max(0, Math.min(max_y, toolFlick.contentY - wheel.angleDelta.y / 2))
        }
    }

    // 修饰键缩写：工具栏只有 66px，Shift 这种全称会被裁掉，完整含义放在悬停提示里
    function pinchLabel(modifier)
    {
        if (modifier === "alt")
        {
            return "A"
        }
        if (modifier === "shift")
        {
            return "S"
        }
        if (modifier === "ctrl_alt")
        {
            return "C+A"
        }
        return "C"
    }

    Flickable
    {
        // 修饰键缩写：工具栏只有 66px，Shift 这种全称会被裁掉，完整含义放在悬停提示里
        function pinchLabel(modifier)
        {
            if (modifier === "alt")
            {
                return "A"
            }
            if (modifier === "shift")
            {
                return "S"
            }
            if (modifier === "ctrl_alt")
            {
                return "C+A"
            }
            return "C"
        }

        id: toolFlick

        anchors.fill: parent
        anchors.margins: 4
        // 顶部 30px 留给标题栏的悬停提示条，不然第一个按钮（返回）会被挡住
        anchors.topMargin: 34
        contentWidth: width
        contentHeight: toolColumn.implicitHeight
        clip: true
        interactive: false
        boundsBehavior: Flickable.StopAtBounds

        Column
        {
            id: toolColumn

            width: parent.width
            spacing: 4

            VideoToolButton
            {
                label: qsTr("返回")
                tip: qsTr("返回上一级（设备息屏时还会点亮屏幕）")
                onClicked: videoController.SendBack()
            }

            VideoToolButton
            {
                label: qsTr("任务")
                tip: qsTr("打开最近任务列表（相当于手机的方框键）")
                onClicked: videoController.SendRecents()
            }

            VideoToolButton
            {
                label: qsTr("桌面")
                tip: qsTr("回到手机桌面（相当于手机的 Home 键）")
                onClicked: videoController.SendHome()
            }

            VideoToolButton
            {
                label: videoController.wheelMode === "drag"
                ? qsTr("滑动 %1").arg(videoController.dragPixels) : qsTr("滚动")
                active: videoController.wheelMode === "drag"
                tip: videoController.wheelMode === "drag"
                ? qsTr("滚轮当前是滑动模式（模拟手指拖动），点一下切回滚动事件")
                : qsTr("滚轮当前是滚动模式（原生滚动事件），点一下切到模拟滑动")
                onClicked: videoController.SetWheelMode(videoController.wheelMode === "drag" ? "scroll" : "drag")
            }

            // 滑动手感：只在滑动模式下有用，上面一组粗调 ±5，下面一组微调 ±1
            Row
            {
                width: parent.width
                spacing: 4
                visible: videoController.wheelMode === "drag"

                VideoToolButton
                {
                    width: (parent.width - parent.spacing) / 2
                    label: qsTr("−5")
                    onClicked: videoController.AdjustDragPixels(-5)
                }

                VideoToolButton
                {
                    width: (parent.width - parent.spacing) / 2
                    label: qsTr("+5")
                    onClicked: videoController.AdjustDragPixels(5)
                }
            }

            Row
            {
                width: parent.width
                spacing: 4
                visible: videoController.wheelMode === "drag"

                VideoToolButton
                {
                    width: (parent.width - parent.spacing) / 2
                    label: qsTr("−1")
                    onClicked: videoController.AdjustDragPixels(-1)
                }

                VideoToolButton
                {
                    width: (parent.width - parent.spacing) / 2
                    label: qsTr("+1")
                    onClicked: videoController.AdjustDragPixels(1)
                }
            }

            // 左键拖拽倍率：调 0.1 一档，最大 3.0（和滚轮无关）
            Row
            {
                width: parent.width
                spacing: 4

                VideoToolButton
                {
                    width: (parent.width - parent.spacing) / 2
                    label: qsTr("−")
                    tip: qsTr("拖拽倍率 -0.1")
                    onClicked: videoController.AdjustDragScale(-1)
                }

                VideoToolButton
                {
                    width: (parent.width - parent.spacing) / 2
                    label: qsTr("+")
                    tip: qsTr("拖拽倍率 +0.1")
                    onClicked: videoController.AdjustDragScale(1)
                }
            }

            Text
            {
                width: parent.width
                height: 20
                text: qsTr("拖拽 %1x").arg(videoController.dragScale.toFixed(1))
                color: videoController.dragScale > 1.0 ? "#5aa9ff" : "#7c8698"
                font.pixelSize: 11
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }

            // 捏合缩放：修饰键 + 滚轮，点一下换下一个修饰键；按着时后面多个圆点
            VideoToolButton
            {
                label: videoController.pinchModifier === "none"
                    ? qsTr("捏合 关")
                    : qsTr("捏合 %1%2").arg(pinchLabel(videoController.pinchModifier))
                        .arg(videoController.pinching ? " ●" : "")
                active: videoController.pinching || videoController.pinchModifier !== "none"
                tip: qsTr("按住 %1 滚轮 = 双指放大/缩小，松开结束").arg(pinchLabel(videoController.pinchModifier))
                onClicked: videoController.CyclePinchModifier()
            }

            // 键位映射：关 → 玩 → 编辑 → 关
            VideoToolButton
            {
                label: videoController.mapMode === 0
                    ? qsTr("映射 关")
                    : (videoController.mapMode === 1 ? qsTr("映射 玩") : qsTr("映射 编"))
                active: videoController.mapMode !== 0
                tip: qsTr("关：键盘照旧；玩：已映射的键走触摸；编辑：画面上摆键位")
                onClicked: videoController.CycleMapMode()
            }

            // 连点：抢票用，按住空格固定 50ms 一次在鼠标位置连点；点一下开关
            VideoToolButton
            {
                label: videoController.clickerInterval > 0
                    ? qsTr("连点 %1").arg(videoController.clickerInterval)
                    : qsTr("连点 关")
                active: videoController.clickerInterval > 0
                tip: qsTr("开启后按住空格键，在鼠标所在位置每 50ms 点击一次；点一下开关")
                onClicked: videoController.CycleClicker()
            }

            VideoToolButton
            {
                label: qsTr("音量 +")
                tip: qsTr("设备音量加一档")
                onClicked: videoController.SendVolumeUp()
            }

            VideoToolButton
            {
                label: qsTr("音量 −")
                tip: qsTr("设备音量减一档")
                onClicked: videoController.SendVolumeDown()
            }

            VideoToolButton
            {
                label: qsTr("截图")
                tip: qsTr("保存当前画面到 screenshots 目录，并复制到剪贴板")
                onClicked: videoController.SaveScreenshot()
            }

            VideoToolButton
            {
                label: qsTr("发给手机")
                tip: qsTr("把电脑剪贴板里的文字写进手机剪贴板，并自动粘贴到当前输入框")
                onClicked: videoController.SendClipboardToDevice()
            }

            VideoToolButton
            {
                label: qsTr("取回电脑")
                tip: qsTr("读取手机剪贴板，写进电脑剪贴板")
                onClicked: videoController.PullClipboardFromDevice()
            }

            VideoToolButton
            {
                label: qsTr("文件首页")
                tip: qsTr("打开手机「文件管理」首页，传过去的文件在 Download/QmlScrcpy")
                onClicked: videoController.OpenUploadDir()
            }

            VideoToolButton
            {
                label: Window.window.displayOff ? qsTr("亮屏") : qsTr("息屏")
                tip: qsTr("只关/开屏幕显示，不动锁屏和电源状态")
                active: Window.window.displayOff
                onClicked:
                {
                    Window.window.displayOff = !Window.window.displayOff
                    videoController.SetDisplayPower(!Window.window.displayOff)
                }
            }

            VideoToolButton
            {
                label: qsTr("电源")
                tip: qsTr("按一下手机电源键：锁屏或点亮屏幕（「息屏」只关显示，不锁屏）")
                onClicked: videoController.SendPower()
            }

            VideoToolButton
            {
                label: qsTr("置顶")
                tip: qsTr("让投屏窗一直显示在其它窗口前面")
                active: Window.window.pinned
                onClicked: Window.window.pinned = !Window.window.pinned
            }

            VideoToolButton
            {
                label: Window.window.visibility === Window.FullScreen ? qsTr("还原") : qsTr("全屏")
                tip: qsTr("投屏窗全屏／还原")
                active: Window.window.visibility === Window.FullScreen
                onClicked: Window.window.visibility = Window.window.visibility === Window.FullScreen
                ? Window.Windowed : Window.FullScreen
            }

            VideoToolButton
            {
                label: qsTr("复位")
                tip: qsTr("把窗口尺寸恢复成默认（横屏 900x400，竖屏按画面比例）")
                onClicked: toolBar.resetRequested()
            }
        }
    }
}
