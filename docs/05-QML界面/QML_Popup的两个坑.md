# QML Popup 在组件里的两个坑

## 一、背景

`MainWindow.qml` 拆组件时，设备菜单和更新面板这两个 Popup 一起搬进了新组件。搬完之后出现两个完全不同的症状：

| 症状 | 实际原因 |
|---|---|
| 点 ▾ **没有任何反应**（日志里 `visible=true`，屏幕上什么都没有） | Popup 的 `parent` 变成了布局，`x/y` 被算进布局坐标，画到窗口外面 |
| 点 ▾ **能弹出来，但再点收不起来** | `closePolicy` 在**按下**时就把 Popup 关了，`onClicked` 随后又把它打开 |

两个都跟 Popup 自身有关，跟业务逻辑无关。

## 二、坑一：parent 决定了 x/y 的坐标系

Popup 的 `x/y` 是**相对父对象**的。原来两个 Popup 直接写在 `MainWindow`（Window 根）下，父对象自动是窗口内容区，坐标天然对得上：

```qml
// MainWindow.qml 根下，父对象 = contentItem
Popup
{
    x: Math.round((controlWindow.width - width) / 2) - 16
    y: 18
}
```

搬进 `DeviceRow`（一个 `ColumnLayout`）之后，父对象变成了布局，同样的 `x/y` 就错位了：

```
设备菜单 Popup：x=28  y=158  → 相对那一列算，实际落到窗口底部外面
日志证据：[popup] labels= 1 x= 28 y= 158 w= 300 h= 77 visible= true
```

**`visible=true` 但屏幕上看不见**，就是这个坑最典型的特征——不是没开，是开在别处。

修法：显式挂到窗口的 Overlay 上，坐标也用 Overlay 做基准：

```qml
Popup
{
    parent: Overlay.overlay
}

// 定位
const origin = serialField.mapToItem(Overlay.overlay, 0, 0)
devicePopup.x = origin.x
devicePopup.y = origin.y + 40
```

**别写 `parent: Window.window.contentItem`**：组件构造时 `Window.window` 还是 `null`，会直接报

```
TypeError: Cannot read property 'contentItem' of null
```

（这个错我在 `DeviceRow` 和 `TitleBar` 上各踩了一次。）

## 三、坑二：closePolicy 先关，onClicked 后跑

想让 ▾ 变成"再点一次收起"，写成这样是不行的：

```qml
onClicked:
{
    if (devicePopup.visible)
    {
        devicePopup.close()
        return
    }
    ...
    devicePopup.open()
}
```

原因是一次的时序：

```
① 鼠标按下
② Popup 的 closePolicy = CloseOnPressOutside 命中（点的确实在弹窗外面）
   → Popup 先关掉，visible 变 false
③ 鼠标松开 → MouseArea 的 onClicked 才执行
   → 这里读 visible 已经是 false → 走 open() 分支 → 又开回来了
```

**看起来就是"怎么点都关不掉"。**

修法：不靠 `visible`，靠"刚刚被关掉"这个时间窗：

```qml
Popup
{
    property real lastClosedMs: 0

    onClosed: lastClosedMs = Date.now()
}

// 按钮里
onClicked:
{
    if (Date.now() - devicePopup.lastClosedMs < 300)
    {
        return
    }
    ...
    devicePopup.open()
}
```

点开着的按钮时：步骤 ② 把它关掉并记下时间，步骤 ③ 落在 300ms 内 → 直接返回，保持关闭。

## 四、一句话记住

```
Popup 的 x/y 认父对象 → 搬进布局就挂 Overlay
Popup 的关闭比 onClicked 早 → 切换状态要用时间窗，不能用 visible
```

## 五、留的坑

- 300ms 这个窗口是拍的：点"外面"关闭之后，如果 300ms 内又点 ▾，会被当成"切换关闭"而不重开
- 另一条路是把 `closePolicy` 改成只留 `CloseOnEscape`，再自己铺一层透明 MouseArea 接管"点外面关闭"；
  那样语义更干净，但要多一个全窗口的覆盖层，这次没做
