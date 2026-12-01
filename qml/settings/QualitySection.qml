import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

// 设置窗的「画质」一段：帧率 / 码率 / 分辨率 / 队列深度 / 解码方式 / 音频开关。
// 从 SettingsWindow.qml 搬出来（原 220~538 行）。
// 码率那套状态（正在用的、下拉里选的、候选列表）也一起搬进来，
// 父窗口只在每次打开时调一次 refresh()，不用再关心"码率下拉选到哪了"。
ColumnLayout
{
    id: qualitySection

    Layout.fillWidth: true
    spacing: 12

    // 码率：appliedMbps 是"正在用的"，selectedMbps 是"下拉里选的"，两者不同说明还没应用
    property int appliedMbps: Math.round(deviceController.videoBitRate / 1000000)
    property int selectedMbps: appliedMbps
    property bool bitrateDirty: selectedMbps !== appliedMbps

    property var bitrateValues: {
        const presets = [4, 8, 12, 16, 20, 24]
        // 正在用的值不是预设（比如 6M）时，把它放到第一项
        return presets.indexOf(appliedMbps) < 0 ? [appliedMbps].concat(presets) : presets
    }
    property var bitrateOptions: {
        const names = [qsTr("流畅"), qsTr("标准"), qsTr("清晰"), qsTr("高清"), qsTr("超清"), qsTr("至臻")]
        const presetLabels = [4, 8, 12, 16, 20, 24].map(function (mbps, i)
        {
            return names[i] + "（" + mbps + " Mbps）"
        })
        return bitrateValues.length > presetLabels.length
            ? [qsTr("当前（%1 Mbps）").arg(appliedMbps)].concat(presetLabels)
            : presetLabels
    }

    // 按 Mbps 找下拉里的位置
    function bitrateIndex(mbps)
    {
        const index = bitrateValues.indexOf(mbps)
        return index >= 0 ? index : 0
    }

    // 分辨率候选：0 = 原生，其余是长边像素；实测 1440 是解码成本与画质的拐点
    property var sizeValues: [0, 1920, 1440, 1080, 720]
    property var sizeOptions: [qsTr("原生（最清晰）"), "1920", qsTr("1440（推荐）"), "1080", "720"]

    function sizeIndex(value)
    {
        const index = sizeValues.indexOf(value)
        return index >= 0 ? index : 0
    }

    // 每次打开设置窗调一次：按当前实际码率重新选一次（应用并重连之后值会变）
    function refresh()
    {
        appliedMbps = Math.round(deviceController.videoBitRate / 1000000)
        selectedMbps = appliedMbps
        bitrateBox.currentIndex = bitrateIndex(selectedMbps)
    }

    // ── 画质 ──
    SectionTitle
    {
        text: qsTr("画质（改完自动重连）")
    }

    RowLayout
    {
        Layout.fillWidth: true
        spacing: 8

        Text
        {
            text: qsTr("帧率")
            color: "#cdd4de"
            font.pixelSize: 12
        }
        ThemedField
        {
            id: fpsField
            Layout.preferredWidth: 70
            text: String(deviceController.videoMaxFps)
            validator: IntValidator
            {
                bottom: 0
                top: 240
            }
        }

        Text
        {
            text: qsTr("码率")
            color: "#cdd4de"
            font.pixelSize: 12
        }
        ThemedComboBox
        {
            id: bitrateBox
            Layout.preferredWidth: 190
            model: bitrateOptions

            ToolTip.text: qsTr("码率越高越清晰；无线下太高会受带宽限制")

            Component.onCompleted:
            {
                currentIndex = bitrateIndex(qualitySection.selectedMbps)
            }

            onActivated:
            {
                qualitySection.selectedMbps = qualitySection.bitrateValues[index]
            }
        }

        Text
        {
            text: qsTr("每帧约 %1 KB @60fps").arg((qualitySection.selectedMbps * 1000 / 8 / 60).toFixed(0))
            color: "#7c8698"
            font.pixelSize: 11
        }

        Item
        {
            Layout.fillWidth: true
        }

        Rectangle
        {
            Layout.preferredWidth: 96
            Layout.preferredHeight: 28
            radius: 6
            color: applyArea.containsMouse ? "#5aa9ff" : "#3f8fdd"

            Text
            {
                anchors.centerIn: parent
                text: qualitySection.bitrateDirty ? qsTr("应用并重连 *") : qsTr("应用并重连")
                color: "#ffffff"
                font.pixelSize: 12
            }

            MouseArea
            {
                id: applyArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked:
                {
                    const fps = parseInt(fpsField.text) || 0
                    deviceController.ApplyVideoSettings(qualitySection.selectedMbps * 1000000, fps)
                    qualitySection.appliedMbps = qualitySection.selectedMbps
                }
            }
        }
    }

    // 分辨率单独一行：和码率挤一行会把右侧顶出窗口
    RowLayout
    {
        Layout.fillWidth: true
        spacing: 8

        Text
        {
            text: qsTr("分辨率")
            color: "#cdd4de"
            font.pixelSize: 12
        }

        ThemedComboBox
        {
            id: sizeBox
            Layout.preferredWidth: 190
            model: sizeOptions

            ToolTip.text: qsTr("长边像素：压得越低越省解码和带宽，画质也越糊；1440 是实测拐点")

            Component.onCompleted:
            {
                currentIndex = qualitySection.sizeIndex(deviceController.videoMaxSize)
            }

            onActivated:
            {
                deviceController.videoMaxSize = qualitySection.sizeValues[index]
            }
        }

        Text
        {
            text: qsTr("改完会重连一次生效")
            color: "#7c8698"
            font.pixelSize: 11
        }

        Item
        {
            Layout.fillWidth: true
        }
    }

    // 队列深度：0 = 只留最新一帧（延迟最低），越大越顺滑但排队会拉高延迟
    RowLayout
    {
        Layout.fillWidth: true
        spacing: 8

        Text
        {
            text: qsTr("队列深度")
            color: "#cdd4de"
            font.pixelSize: 12
        }

        ThemedComboBox
        {
            id: queueBox
            Layout.preferredWidth: 130
            model: [qsTr("0（只留最新一帧）"), qsTr("2（推荐）"), qsTr("4（更顺滑）")]
            // 只给三个值：字段是手改配置时可能被写成别的数，选项收窄到实测过的三档
            property var depthValues: [0, 2, 4]
            currentIndex: Math.max(0, depthValues.indexOf(deviceController.queueDepth))

            ToolTip.text: qsTr("队列越深吸抖越好，但排队会拉高延迟；0 = 只留最新一帧，最跟手")

            onActivated:
            {
                deviceController.queueDepth = queueBox.depthValues[index]
            }
        }

        Text
        {
            text: qsTr("改完立即生效；0 最跟手，4 最顺滑，延迟各差约 8ms/帧")
            color: "#7c8698"
            font.pixelSize: 11
        }

        Item
        {
            Layout.fillWidth: true
        }
    }

    Rectangle
    {
        Layout.fillWidth: true
        height: 1
        color: "#262c36"
    }

    // 解码：硬解（GPU）还是软解（CPU），软解时线程数可调
    RowLayout
    {
        Layout.fillWidth: true
        spacing: 8

        Text
        {
            text: qsTr("解码方式")
            color: "#cdd4de"
            font.pixelSize: 12
        }

        ThemedComboBox
        {
            id: decodeBox
            Layout.preferredWidth: 120
            model: [qsTr("硬解（GPU）"), qsTr("软解（CPU）")]
            currentIndex: deviceController.decodeHardware ? 0 : 1

            ToolTip.text: qsTr("硬解：GPU 解码后拷回内存，跟手；软解：CPU 解码，占用低但画面滞后 2~3 帧")

            onActivated: deviceController.decodeHardware = (index === 0)
        }

        Text
        {
            text: qsTr("软解线程")
            color: deviceController.decodeHardware ? "#5c6675" : "#cdd4de"
            font.pixelSize: 12
        }

        ThemedField
        {
            id: threadField
            Layout.preferredWidth: 60
            enabled: !deviceController.decodeHardware
            text: String(deviceController.decodeThreads)
            horizontalAlignment: TextInput.AlignHCenter
            validator: IntValidator
            {
                bottom: 1
                top: 8
            }

            onEditingFinished:
            {
                const value = parseInt(text) || deviceController.decodeThreads
                deviceController.decodeThreads = value
                text = String(deviceController.decodeThreads)
            }
        }

        Text
        {
            text: qsTr("1~8，4 是默认值；少了解码慢，多了攒帧")
            color: "#7c8698"
            font.pixelSize: 11
        }

        Item
        {
            Layout.fillWidth: true
        }
    }

    // 音频：把设备声音一起传过来（WASAPI 播放，声卡起不来时自动只解码不出声）
    RowLayout
    {
        Layout.fillWidth: true
        spacing: 8

        CheckBox
        {
            id: audioBox
            text: qsTr("转发设备声音")
            font.pixelSize: 12
            checked: deviceController.audioEnabled

            ToolTip.visible: hovered
            ToolTip.text: qsTr("把手机正在放的声音一起传过来；切换后会重连一次让它生效")

            indicator: Rectangle
            {
                implicitWidth: 16
                implicitHeight: 16
                x: audioBox.leftPadding
                y: audioBox.height / 2 - height / 2
                radius: 3
                color: audioBox.checked ? "#3f8fdd" : "#151920"
                border.width: 1
                border.color: audioBox.checked ? "#3f8fdd" : "#2c323c"

                Text
                {
                    anchors.centerIn: parent
                    text: "✓"
                    visible: audioBox.checked
                    color: "#ffffff"
                    font.pixelSize: 11
                }
            }

            contentItem: Text
            {
                leftPadding: audioBox.indicator.width + 6
                text: audioBox.text
                color: "#cdd4de"
                font: audioBox.font
                verticalAlignment: Text.AlignVCenter
            }

            onToggled: deviceController.audioEnabled = checked
        }

        Text
        {
            text: qsTr("默认开；电脑没声音就把它关掉，不影响画面")
            color: "#7c8698"
            font.pixelSize: 11
        }

        Item
        {
            Layout.fillWidth: true
        }
    }
}
