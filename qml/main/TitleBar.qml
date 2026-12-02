import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

// 主窗顶部的标题行：应用名 + 更新红点 + 更新面板 + 设置入口。
// 从 MainWindow.qml 搬出来（原 163~464 行）。悬停提示和更新面板的定位都靠 Window.window，
// 设置按钮只发 settingsRequested，具体怎么开窗由主窗决定。
RowLayout
{
    id: titleBar

    Layout.fillWidth: true

    signal settingsRequested()

    RowLayout
    {
        Layout.fillWidth: true

        Text
        {
            text: qsTr("QmlScrcpy")
            color: "#e6ebf2"
            font.pixelSize: 17
            font.bold: true
        }

        Item
        {
            Layout.fillWidth: true
        }

        // 更新面板：红标点开就是这里
        Popup
        {
            id: updatePopup

        // 挂到窗口的 Overlay：父对象是布局时，Popup 的 x/y 会算进布局坐标，画到看不见的地方
        parent: Overlay.overlay

            width: 320
            padding: 10
            x: Math.round((Overlay.overlay.width - width) / 2) - 16
            y: 18
            modal: true
            closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

            background: Rectangle
            {
                radius: 8
                color: "#1b1f26"
                border.width: 1
                border.color: "#2c323c"
            }

            contentItem: Column
            {
                spacing: 8

                Text
                {
                    text: qsTr("发现新版本 %1").arg(updateChecker.latestVersion)
                    color: "#e6ebf2"
                    font.pixelSize: 14
                    font.bold: true
                }

                Text
                {
                    width: parent.width
                    text: updateChecker.notes
                    color: "#9aa4b2"
                    font.pixelSize: 11
                    wrapMode: Text.WordWrap
                    visible: updateChecker.notes.length > 0
                }

                // 下载进度：只有在下载中或刚下载完才显示
                Rectangle
                {
                    width: parent.width
                    height: 6
                    radius: 3
                    visible: updateChecker.downloading || updateChecker.downloadStatus.length > 0
                    color: "#2c323c"

                    Rectangle
                    {
                        width: parent.width * updateChecker.downloadProgress
                        height: parent.height
                        radius: 3
                        color: "#3f8fdd"
                    }
                }

                Text
                {
                    width: parent.width
                    text: updateChecker.downloadStatus
                    color: "#8b93a3"
                    font.pixelSize: 10
                    visible: updateChecker.downloadStatus.length > 0
                }

                Row
                {
                    width: parent.width
                    spacing: 8
                    layoutDirection: Qt.RightToLeft

                    // 主按钮：能自动更新就下载+安装，否则直接开浏览器
                    Rectangle
                    {
                        width: 92
                        height: 28
                        radius: 6
                        color: primaryArea.containsMouse ? "#5aa9ff" : "#3f8fdd"

                        Text
                        {
                            anchors.centerIn: parent
                            text:
                            {
                                if (updateChecker.downloading)
                                {
                                    return qsTr("取消")
                                }
                                if (updateChecker.downloadStatus.indexOf(qsTr("可以安装")) >= 0)
                                {
                                    return qsTr("立即安装")
                                }
                                return updateChecker.canAutoUpdate ? qsTr("立即更新") : qsTr("去下载")
                            }
                            color: "#ffffff"
                            font.pixelSize: 12
                        }

                        MouseArea
                        {
                            id: primaryArea
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked:
                            {
                                if (updateChecker.downloading)
                                {
                                    updateChecker.CancelDownload()
                                    return
                                }
                                if (updateChecker.downloadStatus.indexOf(qsTr("可以安装")) >= 0)
                                {
                                    updateChecker.InstallAndRestart()
                                    return
                                }
                                if (updateChecker.canAutoUpdate)
                                {
                                    updateChecker.StartDownload()
                                    return
                                }
                                updateChecker.OpenDownloadPage()
                            }
                        }
                    }

                    // 次按钮：手动下载页（静默安装失败时的退路）
                    Rectangle
                    {
                        width: 92
                        height: 28
                        radius: 6
                        color: secondaryArea.containsMouse ? "#2e343e" : "#242932"
                        border.width: 1
                        border.color: "#333945"

                        Text
                        {
                            anchors.centerIn: parent
                            text: qsTr("下载页")
                            color: "#cdd4de"
                            font.pixelSize: 12
                        }

                        MouseArea
                        {
                            id: secondaryArea
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            // 这里必须调 OpenDownloadPage：之前全局改红标时被误改成 updatePopup.open()，
                            // 表现就是"点下载页没反应"
                            onClicked: updateChecker.OpenDownloadPage()
                        }
                    }

                    // 关闭：本次先不更新
                    Rectangle
                    {
                        width: 60
                        height: 28
                        radius: 6
                        color: laterArea.containsMouse ? "#2e343e" : "#242932"
                        border.width: 1
                        border.color: "#333945"

                        Text
                        {
                            anchors.centerIn: parent
                            text: qsTr("稍后")
                            color: "#cdd4de"
                            font.pixelSize: 12
                        }

                        MouseArea
                        {
                            id: laterArea
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: updatePopup.close()
                        }
                    }
                }
            }
        }

        // 有新版本时的红标：点了直接开浏览器去下载（链接来自 latest.json）

        Rectangle
        {
            id: updateBadge

            visible: updateChecker.updateAvailable || updateChecker.updateRequired
            Layout.preferredWidth: updateBadgeText.implicitWidth + 20
            Layout.preferredHeight: 26
            radius: 6
            color: updateChecker.updateRequired
                   ? (updateBadgeArea.containsMouse ? "#d9534f" : "#b8403b")
                   : (updateBadgeArea.containsMouse ? "#c07a1a" : "#9a6314")

            Text
            {
                id: updateBadgeText
                anchors.centerIn: parent
                text: updateChecker.updateRequired
                      ? qsTr("必须更新 %1").arg(updateChecker.latestVersion)
                      : qsTr("新版 %1").arg(updateChecker.latestVersion)
                color: "#ffffff"
                font.pixelSize: 12
            }

            MouseArea
            {
                id: updateBadgeArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onEntered:
                {
                    Window.window.hintAnchor = updateBadge
                    Window.window.hint = updateChecker.notes.length > 0
                                         ? qsTr("发现 %1：%2（点击去下载）").arg(updateChecker.latestVersion).arg(updateChecker.notes)
                                         : qsTr("发现新版本 %1，点击去下载").arg(updateChecker.latestVersion)
                }
                onExited:
                {
                    Window.window.hint = ""
                    Window.window.hintAnchor = null
                }
                onClicked: updatePopup.open()
            }
        }

        // 设置入口：画质、快捷键、命令行、恢复默认都在里面
        Rectangle
        {
            id: settingsToggle

            Layout.preferredWidth: 76
            Layout.preferredHeight: 26
            radius: 6
            color: settingsArea.containsMouse ? "#2e343e" : "#242932"
            border.width: 1
            border.color: "#333945"

            Text
            {
                anchors.centerIn: parent
                text: qsTr("设置")
                color: "#cdd4de"
                font.pixelSize: 12
            }

            MouseArea
            {
                id: settingsArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onEntered:
                {
                    Window.window.hintAnchor = settingsToggle
                    Window.window.hint = qsTr("设置：画质、快捷键、命令行、恢复默认配置")
                }
                onExited:
                {
                    Window.window.hint = ""
                    Window.window.hintAnchor = null
                }
                onClicked: titleBar.settingsRequested()
            }
        }
    }
}
