import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import QmlScrcpy 1.0
import "components"
import "video"

// 投屏窗：一扇窗口里水平排两块 —— 左边是"视频窗（标题栏 + 画面）"，右边是工具栏列。
//
// 为什么不拆成两个窗口：拆开时位置要绑定跟随、最小化要手动同步、transientParent 还会把两扇窗
// 绑成 owner 关系（主窗最小化把它们一起藏掉）。放在同一扇窗口里，这些全靠布局保证。
//
// 尺寸按"横屏 / 竖屏"分开记：横屏看电影、竖屏刷手机，用户对两种姿势的窗口大小要求不一样。
Window
{
    id: videoWindow

    property alias fps: videoSurface.fps
    property alias frameSize: videoSurface.frameSize
    property bool applying: false                                                               // 正在由代码改窗口，此时的 onXxxChanged 不记录
    property bool ready: false                                                                  // 首帧处理完之前不记尺寸
    property bool landscape: false                                                              // 当前帧是不是横向
    property bool pinned: false                                                                 // 置顶
    property bool displayOff: false                                                             // 只用来切按钮文字，真实状态在设备那边
    property string hint: ""                                                                    // 工具栏按钮悬停时的说明，显示在标题栏

    readonly property int toolBarWidth: 64                                                      // 右侧工具栏列宽

    width: 460
    height: 900
    minimumWidth: toolBarWidth + 200
    minimumHeight: 268
    // 启动时只显示主窗；连上会话才把投屏窗亮出来，断开就收起
    visible: false
    // 标题显示当前设备：有线是序列号，无线是 IP:端口
    title: deviceController.deviceName.length > 0
           ? "QmlScrcpy — " + deviceController.deviceName : qsTr("QmlScrcpy — 投屏")
    color: "#000000"
    flags: Qt.Window | Qt.FramelessWindowHint | (pinned ? Qt.WindowStaysOnTopHint : Qt.NoHint)

    // 横屏和竖屏各记一套几何和位置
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

    function geometryKey()
    {
        return landscape ? "video_window_landscape" : "video_window"
    }

    function positionKey()
    {
        return landscape ? "video_pos_landscape" : "video_pos"
    }

    function placeTestWindow()
    {
        if (!appSettings.TestWindowRight())
        {
            return
        }
        pinned = true
        const testScreen = appSettings.TestWindowScreenGeometry()
        if (testScreen.width > 0 && testScreen.height > 0)
        {
            x = testScreen.x + testScreen.width - width - 16
            y = testScreen.y + 16
            return
        }
        // 没有取到测试屏时按当前屏幕兜底，避免测试窗口跑到整个虚拟桌面的最右端。
        x = Screen.virtualX + Screen.width - width - 16
        y = Screen.virtualY + 16
    }

    // 一个按钮：文字 + 选中态配色 + 悬停提示 + 点击回调

    RowLayout
    {
        anchors.fill: parent
        spacing: 0

        // 视频窗：标题栏 + 画面，竖向排
        ColumnLayout
        {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            // 标题栏：拖动 + 最小化 / 关闭（实现见 video/VideoTitleBar.qml）
            VideoTitleBar
            {
                // 组件内部的高度算不进外部的窗口尺寸计算，这里必须留一个 id 给下面几处用
                id: titleBar

                title:
                {
                    let text = deviceController.deviceName.length > 0
                            ? deviceController.deviceName : qsTr("未连接")
                    if (videoSurface.decodeMode.length > 0)
                    {
                        text += "   " + videoSurface.decodeMode
                    }
                    if (videoWindow.fps > 0)
                    {
                        text += "   " + videoWindow.fps + " fps"
                    }
                    if (videoWindow.frameSize.width > 0)
                    {
                        text += "   " + videoWindow.frameSize.width + "x" + videoWindow.frameSize.height
                    }
                    return text
                }

                onMinimizeRequested: videoWindow.showMinimized()

                onCloseRequested:
                {
                    if (deviceController.connected)
                    {
                        deviceController.Disconnect()
                    }
                    videoWindow.visible = false
                }
            }

            // 画面 + 右下角缩放把手放同一个 Item：把手坐标不依赖工具栏，不会算错到左边
            Item
            {
                Layout.fillWidth: true
                Layout.fillHeight: true

                VideoSurface
                {
                    id: videoSurface
                    objectName: "videoSurface"
                    anchors.fill: parent
                    keepAspect: false                                                           // 窗口比例已经跟着帧走了，这里直接拉满
                }

                // 点击落点标记：按下时在鼠标位置闪一下，旁边显示换算出的设备坐标。
                // 用途是肉眼核对"我点的位置"和"手机上反应的位置"，长时间使用后如果对不上，一看便知。
                // 点击落点标记：按下时在鼠标位置闪一下并显示设备坐标（实现见 video/ClickMarker.qml）
                ClickMarker
                {
                    surface: videoSurface
                }

                // 键位映射叠加层：只在「映射 编辑」时出现，圆点位置就是触摸落点
                // 键位映射叠加层：只在「映射 编辑」时出现（实现见 video/KeyMapOverlay.qml）
                KeyMapOverlay
                {
                    anchors.fill: parent
                }
                // 文件拖放：把文件拖进画面就推到手机 Download/，拖动时给个高亮提示
                DropArea
                {
                    id: fileDrop

                    anchors.fill: parent

                    // 拖动时只画边框 + 一行提示，不铺整块半透明底：整块混合会让拖拽过程明显掉帧
                    Rectangle
                    {
                        anchors.fill: parent
                        color: "transparent"
                        visible: fileDrop.containsDrag
                        border.width: 2
                        border.color: "#5aa9ff"

                        Rectangle
                        {
                            anchors.centerIn: parent
                            width: hintText.implicitWidth + 24
                            height: 34
                            radius: 6
                            color: "#0f2033"
                            border.width: 1
                            border.color: "#5aa9ff"

                            Text
                            {
                                id: hintText
                                anchors.centerIn: parent
                                text: qsTr("松手传到手机 Download/")
                                color: "#dce9f8"
                                font.pixelSize: 13
                            }
                        }
                    }

                    onDropped:
                    {
                        if (drop.hasUrls)
                        {
                            videoController.PushFiles(drop.urls)
                        }
                    }
                }

                // 右下角拖拽改尺寸：底色 + 三条 2px 斜线，一眼能看见
                Rectangle
                {
                    id: resizeGrip

                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    width: 18
                    height: 18
                    color: "#2a2a2a"

                    Repeater
                    {
                        model: 3

                        Rectangle
                        {
                            width: 13
                            height: 2
                            color: "#b8b8b8"
                            rotation: -45
                            x: 3 + index * 4
                            y: 12 - index * 4
                        }
                    }
                }

                MouseArea
                {
                    id: resizeArea

                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    width: 18
                    height: 18
                    cursorShape: Qt.SizeFDiagCursor
                    property point pressGlobal
                    property size pressSize

                    onPressed:
                    {
                        pressGlobal = mapToGlobal(mouse.x, mouse.y)
                        pressSize = Qt.size(videoWindow.width, videoWindow.height)
                    }
                    onPositionChanged:
                    {
                        if (!pressed)
                        {
                            return
                        }
                        const current = mapToGlobal(mouse.x, mouse.y)
                        videoWindow.width = Math.max(videoWindow.minimumWidth,
                                                     pressSize.width + (current.x - pressGlobal.x))
                        videoWindow.height = Math.max(videoWindow.minimumHeight,
                                                      pressSize.height + (current.y - pressGlobal.y))
                    }
                }
            }
        }

        // 视频区和工具栏之间的分隔线，全屏收起工具栏时一起隐藏
        Rectangle
        {
            Layout.preferredWidth: 1
            Layout.fillHeight: true
            color: "#2a2a2a"
        }

        // 工具栏：拖动条 + 可滚动按钮列（实现见 video/VideoToolBar.qml）
        VideoToolBar
        {
            Layout.preferredWidth: videoWindow.toolBarWidth
            Layout.fillHeight: true

            onResetRequested: videoWindow.resetToDefault()
        }
    }

    // 左上角也能缩放：右下角保持不动，窗口往左上去长
    Rectangle
    {
        anchors.left: parent.left
        anchors.top: parent.top
        width: 16
        height: 16
        color: "transparent"

        Repeater
        {
            model: 3

            Rectangle
            {
                width: 11
                height: 1
                color: "#6a6a6a"
                rotation: -45
                x: 2 + index * 4
                y: 2 + index * 4
            }
        }
    }

    MouseArea
    {
        id: resizeTopLeftArea

        anchors.left: parent.left
        anchors.top: parent.top
        width: 16
        height: 16
        cursorShape: Qt.SizeFDiagCursor
        property point pressGlobal
        property rect pressRect

        onPressed:
        {
            pressGlobal = mapToGlobal(mouse.x, mouse.y)
            pressRect = Qt.rect(videoWindow.x, videoWindow.y, videoWindow.width, videoWindow.height)
        }
        onPositionChanged:
        {
            if (!pressed)
            {
                return
            }
            const current = mapToGlobal(mouse.x, mouse.y)
            const wantWidth = pressRect.width - (current.x - pressGlobal.x)
            const wantHeight = pressRect.height - (current.y - pressGlobal.y)
            // 先夹住最小尺寸，再按"右下角不动"反推 x/y，不然拖过头窗口会抖
            videoWindow.width = Math.max(videoWindow.minimumWidth, wantWidth)
            videoWindow.height = Math.max(videoWindow.minimumHeight, wantHeight)
            videoWindow.x = pressRect.x + (pressRect.width - videoWindow.width)
            videoWindow.y = pressRect.y + (pressRect.height - videoWindow.height)
        }
    }

    // 悬停提示条：整窗宽盖在标题栏上，标题栏自己塞不下长句
    Rectangle
    {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 30
        color: "#12233a"
        visible: videoWindow.hint.length > 0
        z: 10

        Text
        {
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 10
            verticalAlignment: Text.AlignVCenter
            text: videoWindow.hint
            color: "#9cc4ff"
            font.pixelSize: 13
            elide: Text.ElideRight
        }
    }

    // 最外层一圈细边框：无边框窗口没有系统边框，不加这个看不出窗口边界在哪
    Rectangle
    {
        anchors.fill: parent
        color: "transparent"
        border.color: "#3f3f3f"
        border.width: 1
    }

    Component.onCompleted:
    {
        // 主窗最小化不该带走这扇窗：Qt 的 componentComplete 会把 transientParent 设回父窗口，这里清掉
        transientParent = null

        // QML 加载时可能已经连上了（自启动连上次设备），按当前状态决定露不露脸
        visible = deviceController.connected
        deviceController.RegisterWindow(videoWindow)
        videoController.SetSurface(videoSurface)

        applying = true
        const position = appSettings.VideoPosition("video_pos")
        if (!appSettings.TestWindowRight() && position.x >= 0 && position.y >= 0)
        {
            x = position.x
            y = position.y
        }
        applying = false
        placeTestWindow()
    }

    // 用系统方式关窗（Alt+F4）也要断开，保持"没有窗口 = 没有连接"
    onClosing:
    {
        if (deviceController.connected)
        {
            deviceController.Disconnect()
        }
    }

    // 窗口级快捷键：先于画面里的按键处理，所以这几个组合不会再发给设备。
    // 组合来自设置窗，留空表示禁用（binding 会取到空串，Shortcut 自动失效）
    Shortcut
    {
        sequence: deviceController.shortcutBack
        enabled: deviceController.shortcutBack.length > 0
        onActivated: videoController.SendBack()
    }

    Shortcut
    {
        sequence: deviceController.shortcutHome
        enabled: deviceController.shortcutHome.length > 0
        onActivated: videoController.SendHome()
    }

    Shortcut
    {
        sequence: deviceController.shortcutScreenshot
        enabled: deviceController.shortcutScreenshot.length > 0
        onActivated: videoController.SaveScreenshot()
    }

    Shortcut
    {
        sequence: deviceController.shortcutFullscreen
        enabled: deviceController.shortcutFullscreen.length > 0
        onActivated: videoWindow.visibility = videoWindow.visibility === Window.FullScreen
                                      ? Window.Windowed : Window.FullScreen
    }

    // 会话连通状态一变就跟着显示/收起；用户手动关窗（visible=false）不会被强制拉回来，
    // 下次连接才重新出现
    Connections
    {
        target: deviceController

        function onConnectedChanged()
        {
            videoWindow.visible = deviceController.connected
        }
    }

    // 按当前帧比例把窗口调成"刚好装下画面 + 工具栏"
    function fitToFrame()
    {
        if (frameSize.width <= 0)
        {
            return
        }
        const ratio = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
        const frameRatio = frameSize.height / frameSize.width
        const maxWidth = Screen.desktopAvailableWidth * 0.9
        const maxHeight = Screen.desktopAvailableHeight * 0.85 - titleBar.height

        let wantWidth = frameSize.width / ratio + toolBarWidth
        let wantHeight = (wantWidth - toolBarWidth) * frameRatio
        if (wantHeight > maxHeight)
        {
            wantHeight = maxHeight
            wantWidth = wantHeight / frameRatio + toolBarWidth
        }
        if (wantWidth > maxWidth)
        {
            wantWidth = maxWidth
            wantHeight = (wantWidth - toolBarWidth) * frameRatio
        }

        applying = true
        width = Math.max(minimumWidth, Math.round(wantWidth))
        height = Math.max(minimumHeight, Math.round(wantHeight) + titleBar.height)
        applying = false
    }

    // 复位：把这个姿势的尺寸记录删掉，立刻套回默认值（横屏 900x400，竖屏按帧比例）
    function resetToDefault()
    {
        appSettings.ResetVideoGeometry(geometryKey())

        if (frameSize.width <= 0)
        {
            return
        }

        applying = true
        if (landscape)
        {
            width = Math.min(900, Math.round(Screen.desktopAvailableWidth * 0.9))
            height = Math.min(400 + titleBar.height, Math.round(Screen.desktopAvailableHeight * 0.9))
            applying = false
        } else
        {
            applying = false
            fitToFrame()
        }
        saveTimer.restart()
    }

    // 帧尺寸变化：首次定尺寸；横竖屏翻转时切到那一边记住的尺寸
    onFrameSizeChanged:
    {
        if (frameSize.width <= 0)
        {
            return
        }

        const nowLandscape = frameSize.width > frameSize.height
        if (!ready)
        {
            landscape = nowLandscape
            const saved = appSettings.VideoGeometry(geometryKey())
            if (saved.width > 0)
            {
                applying = true
                width = Math.max(minimumWidth, saved.width)
                height = Math.max(minimumHeight, saved.height)
                applying = false
            } else if (nowLandscape)
            {
                // 横屏第一次出现时的默认尺寸：900x400 的画面区，够看清又不占满屏幕
                applying = true
                width = Math.min(900, Math.round(Screen.desktopAvailableWidth * 0.9))
                height = Math.min(400 + titleBar.height, Math.round(Screen.desktopAvailableHeight * 0.9))
                applying = false
            } else
            {
                fitToFrame()
            }
            ready = true
            placeTestWindow()
            // 立刻把自动定好的尺寸记下来，否则下次启动又要重新猜
            saveTimer.restart()
            return
        }

        if (nowLandscape === landscape)
        {
            return
        }

        // 换姿势：尺寸和位置都先存到旧的那一边，再取新姿势记住的值
        appSettings.SaveVideoGeometry(geometryKey(), x, y, width, height)
        appSettings.SaveVideoPosition(positionKey(), x, y)
        landscape = nowLandscape

        // 位置按姿势分开恢复，横屏和竖屏各回各的地方，不共用左上角
        const saved_position = appSettings.VideoPosition(positionKey())
        if (saved_position.x >= 0 && saved_position.y >= 0)
        {
            applying = true
            x = saved_position.x
            y = saved_position.y
            applying = false
        }

        const saved = appSettings.VideoGeometry(geometryKey())
        if (saved.width > 0)
        {
            applying = true
            width = Math.max(minimumWidth, saved.width)
            height = Math.max(minimumHeight, saved.height)
            applying = false
        } else if (nowLandscape)
        {
            // 第一次进横屏：用默认 900x400，别按帧比例算（那样会撑得很大，用户得手动点复位）
            applying = true
            width = Math.min(900, Math.round(Screen.desktopAvailableWidth * 0.9))
            height = Math.min(400 + titleBar.height, Math.round(Screen.desktopAvailableHeight * 0.9))
            applying = false
        } else
        {
            fitToFrame()
        }

        // 切过来的这套尺寸也记下来（用户没调过就是自动算的那套）
        saveTimer.restart()
    }

    // 位置和尺寸都在"停手 400ms 之后"才写盘。
    // 以前每个 onXxxChanged 都写一次，拖动时一秒上百次 QSettings::sync()，
    // 落盘把 UI 卡住好几秒，看起来就是"窗口不跟手"。
    Timer
    {
        id: saveTimer

        interval: 700
        repeat: false
        onTriggered:
        {
            // 一次性交给后台线程：主线程写 ini 会卡那么一下
            appSettings.SaveVideoStateAsync(videoWindow.positionKey(), videoWindow.x, videoWindow.y,
                                            videoWindow.geometryKey(),
                                            ready ? videoWindow.width : -1,
                                            ready ? videoWindow.height : -1)
        }
    }

    onXChanged: scheduleSave()
    onYChanged: scheduleSave()
    onWidthChanged: scheduleSave()
    onHeightChanged: scheduleSave()

    function scheduleSave()
    {
        if (applying)
        {
            return
        }
        saveTimer.restart()
    }
}
