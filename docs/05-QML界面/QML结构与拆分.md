# QML 结构与拆分

## 一、背景

三个窗口的 QML 从 P1 一直涨到 3300 多行，最厚的 `VideoWindow.qml` 1328 行、`SettingsWindow.qml` 1171 行。
代码本身没错，但**读的时候得折叠才能找到边界**——一个文件里同时住着窗口本体、标题栏、工具栏、
叠加层、五段手抄的下拉样式。这篇记拆开的过程和规矩。

## 二、计划

```
第一步  抽共用控件（ComboBox / TextField）      ← 先删重复，风险最低
第二步  拆 VideoWindow 的块（标题栏 / 工具栏 / 叠加层 / 落点标记）
第三步  拆 SettingsWindow 的三段（画质 / 快捷键 / 其他）
第四步  拆 MainWindow 的设备行
```

目标：**没有文件超过 500 行，绝大多数在 300 以内。**

## 三、实录

### 3.1 先说结论：QML 分目录没有想象中麻烦

我们用的是普通 qrc 打包，不是 `qt_add_qml_module`，所以拆目录只需要三步：

```xml
<!-- qml.qrc：每个新文件加一行 -->
<file>qml/components/ThemedComboBox.qml</file>
```

```qml
// 用的一方加一行 import（相对当前文件所在目录）
import "components"
```

```
子目录里的文件要引用父目录的组件 → import "../components"
```

**不用改 CMake、不用管 URI/module，资源目录结构跟着 qrc 走。**

### 3.2 第一步：抽出两个共用控件（-352 行）

拆之前数了一下重复：

```
ComboBox 5 处，每处 40 行样式（background / contentItem / indicator / delegate / popup）
TextField 7 处，每处 20 行（background / 圆角 / 边框 / 内边距）
```

于是：

```
qml/components/ThemedComboBox.qml    深色下拉，用法和原生 ComboBox 一样
qml/components/ThemedField.qml       深色输入框，用法和原生 TextField 一样
```

调用点从 40 行变成这样：

```qml
ThemedComboBox
{
    id: bitrateBox
    Layout.preferredWidth: 190
    model: bitrateOptions

    ToolTip.text: qsTr("码率越高越清晰；无线下太高会受带宽限制")

    Component.onCompleted:
    {
        currentIndex = bitrateIndex(settingsWindow.selectedMbps)
    }

    onActivated:
    {
        settingsWindow.selectedMbps = settingsWindow.bitrateValues[index]
    }
}
```

`model` / `currentIndex` / `onActivated` / `displayText` 全都保留，业务代码一行没改。

**行数变化：**

| 文件 | 改前 | 改后 |
|---|---|---|
| `SettingsWindow.qml` | 1171 | **819** |
| `VideoWindow.qml` | 1328 | 1307 |
| `MainWindow.qml` | 825 | 813 |
| 新增两个组件 | — | +118 |

### 3.3 踩的坑：脚本替换把 QML 拆坏了两次

**第一次：残留孤立的大括号**

我写了个脚本把 `ComboBox` 整块换成 `ThemedComboBox`，只保留 `id / model / currentIndex / ToolTip / 回调`，
把五段样式子块扔掉。判断规则是"这一行以 `background:` 这种键开头就跳过"。

结果漏了一种写法：

```qml
background: Rectangle      ← 键在这一行
{                          ← 左括号在下一行
    ...
}
```

跳过了键，却没跳过它下面那一块，于是留下悬挂的 `{ ... }`，QML 报：

```
qrc:/qml/SettingsWindow.qml:522:17: Incomplete binding, expected token `:` or `{`
Type SettingsWindow unavailable → 整个界面加载失败
```

修法：判断是样式键之后，**先看下一行是不是 `{`**，是就把整块吃掉。重写脚本后才干净。

**第二次：`import` 插错位置**

想给三个文件加 `import "components"`，用 `-replace` 按"每一条 import 后面插一行"，结果：

- 正则匹配了每一行 import → 插了三遍
- 替换串里的 `` `r`n `` 在单引号里是字面量 → 写出了三个反引号
- 这条坏行还把紧随其后的 `import QtQuick.Layouts` 一起吃了

修法：老老实实按行处理——**找到最后一条 import 的行号，在它后面插一行**，不要用正则批量替换。

**教训**：QML 是"语法错了整个界面白屏"的语言，用脚本批量改必须做到：
每改一次就跑一遍，看日志有没有 `Incomplete binding` / `Type ... unavailable`（不是看关键词，而是**按级别列筛 WARN/ERROR**）。

### 3.4 验证方式

```
① 编译 0 错误
② 启动后日志 WARN/ERROR 计数 = 0（按级别列筛，不按关键词猜）
③ 连接正常：QSize(654, 1440)
④ 打开设置窗截图，逐个核对四个下拉、五个输入框的样式/对齐/禁用态
```

截图确认无误后才提交。

### 3.5 第二步：拆投屏窗（1328 → 597 行）

按"自包含程度"从高到低拆，一次一块：

| 新文件 | 行数 | 原位置 |
|---|---|---|
| `video/ClickMarker.qml` | 78 | 点击落点标记（父窗口传 `surface`，组件自己接 `SigClicked`） |
| `video/VideoToolButton.qml` | 53 | 内联 `component ToolButton`；悬停说明改走 `Window.window.hint` |
| `video/KeyMapOverlay.qml` | 230 | 键位编辑叠加层整块 |
| `video/VideoTitleBar.qml` | 118 | 标题栏 + 拖动 + 最小化/关闭；只发 `minimizeRequested/closeRequested` |
| `video/VideoToolBar.qml` | 334 | 背景 + 拖动区 + 滚轮滚动 + 按钮列；复位走 `resetRequested()` 信号 |

**VideoWindow.qml 从 1328 行降到 597 行**，剩下的都是窗口本体：几何记忆、缩放把手、
文件拖放、悬停提示条和一堆槽函数。

**一条必须记住的纪律：改一块，立刻提交。** 这次中途 `git checkout` 想还原一个被脚本改坏的文件，
把三块"已改好、未提交"的拆分一起还原掉了，白干一轮。大文件重构的容错方式是**小步提交**，不是小心翼翼。

### 3.6 拆块时统一用"信号出、属性入"

搬出去的组件不能再引用父窗口的 id，两种改法：

```
组件要知道父窗口的状态 → 读 Window.window.xxx（息屏、置顶、全屏、悬停提示都用这招）
组件要触发父窗口的行为 → 发信号（minimizeRequested / closeRequested / resetRequested）
父窗口要告诉组件数据 → 普通属性（title / surface）
```

**好处**：组件的依赖从"整个父窗口"缩小成"一个属性和两三个信号"，测试和复用都容易了。

### 3.7 第三步：拆设置窗（1171 → 192 行）

设置窗按「三段 + 共用标题」拆：

| 新文件 | 行数 | 内容 |
|---|---|---|
| `components/SectionTitle.qml` | 8 | 分组标题（原内联 component） |
| `settings/QualitySection.qml` | 372 | 帧率 / 码率 / 分辨率 / 队列 / 解码 / 音频 |
| `settings/ShortcutSection.qml` | 125 | 五行按键 + 保存按钮（内联 ShortcutRow 一起搬） |
| `settings/OtherSection.qml` | 98 | 命令行开关 + 恢复默认 + 说明 |

**关键一步是把状态一起搬走。** 码率那套（`appliedMbps` / `selectedMbps` / `bitrateValues` /
`bitrateIndex()`）原在窗口根部，`onVisibleChanged` 里直接改 `bitrateBox.currentIndex`。
搬进组件后根部只剩：

```qml
onVisibleChanged:
{
    if (visible)
    {
        qualitySection.refresh()
    }
}
```

**耦合从"一堆属性 + 一个子对象 id"降到"一个方法"。**

### 3.8 第四步：拆主窗（813 → 569 行）

| 新文件 | 行数 | 内容 |
|---|---|---|
| `components/ActionButton.qml` | 47 | 操作按钮（原内联 component） |
| `main/DeviceRow.qml` | 195 | 串号输入 + 设备菜单 + 刷新/连接/断开，连下拉 Popup 一起搬 |

设备下拉的 Popup 原来在窗口顶层，靠 `serialField` 定位；搬进 `DeviceRow` 后两者在同一文件，
定位改成相对 `Window.window.contentItem`。

### 3.9 拆完之后的账

| 窗口 | 改前 | 改后 |
|---|---|---|
| `VideoWindow.qml` | 1328 | **597** |
| `SettingsWindow.qml` | 1171 | **192** |
| `MainWindow.qml` | 813 | **569** |
| 三个窗口合计 | 3312 | **1358** |
| 组件（13 个） | 0 | 1761 |
| QML 总计 | 3324 | 3119 |

**总行数少了 205 行**（重复样式收拢的收益），但更重要的是：**单个文件最大 597 行，没有超过 600 的**。

### 3.10 拆组件时才暴露的两类问题

**第一类：import 缺什么补什么。** 从主文件搬出去的组件不知道主文件 import 过什么：

| 报错 | 缺什么 |
|---|---|
| `"components": no such directory` | 子目录要 `import "../components"` |
| `Label is not a type` | 缺 `import QtQuick.Controls` |
| `Non-existent attached object` | 缺 `import QtQuick.Layouts` |

**第二类：信号处理器里的隐式参数。** 原来写在窗口里的处理器可以直接用注入的 `mouse`：

```qml
onPressed:
{
    pressWindow = Qt.point(videoWindow.x, videoWindow.y)      // 靠注入的 mouse.x
}
```

搬进组件后 Qt 6 报：

```
Parameter "mouse" is not declared. Injection of parameters into signal handlers is deprecated.
```

改成显式参数就好：

```qml
onPressed: (mouse) =>
{
    pressWindow = Qt.point(Window.window.x, Window.window.y)
}
```

### 3.11 补一刀：标题行也搬出去了（569 → 284）

第 3.8 节说"标题栏和更新面板故意不拆"，后来还是拆了——因为设备菜单和更新面板这两个 Popup
跟着组件搬的时候暴露了两个坑（见《QML_Popup的两个坑.md》），干脆一次处理干净：

| 新文件 | 行数 | 内容 |
|---|---|---|
| `main/TitleBar.qml` | 305 | 应用名 + 更新红点 + 更新面板 Popup + 设置入口 |

`MainWindow.qml`：569 → **284 行**，只剩窗口壳、两个 Timer、两个子窗口声明和状态行。

设置按钮的点击原来是"自己算居中位置再开窗"，现在只发 `settingsRequested()`，
居中逻辑回到主窗——组件只表达意图，不碰别的窗口。

### 3.12 拆完之后的回归：一个看不见的 id

拆组件时最容易漏的不是 import，是**外部还在引用组件内部的 id**。

标题栏搬进 `video/VideoTitleBar.qml` 之后，它内部的 `id: titleBar` 只在这个组件里可见，
但 `VideoWindow.qml` 里还有 5 处在用它算高度：

```
441  const maxHeight = Screen.desktopAvailableHeight * 0.85 - titleBar.height
458  height = Math.max(minimumHeight, Math.round(wantHeight) + titleBar.height)
476  height = Math.min(400 + titleBar.height, Math.round(Screen.desktopAvailableHeight * 0.9))
510  height = Math.min(400 + titleBar.height, ...)
554  height = Math.min(400 + titleBar.height, ...)
```

这些表达式在运行时会抛 `ReferenceError: titleBar is not defined`，**函数当场中断**。
表现出来就是「复位」按钮点了没反应，同时拖拽改尺寸、横竖屏切换也跟着坏——但用户只会看到最明显的那一个。

修法一行：

```qml
VideoTitleBar
{
    // 组件内部的高度算不进外部的窗口尺寸计算，这里必须留一个 id 给下面几处用
    id: titleBar
}
```

**检查清单（搬完一个组件之后逐条过）：**

```
① 这个组件的根对象原来有 id 吗？外部有没有 id.xxx 的引用？→ 给实例补 id
② 组件内部用到的 Qt 模块都 import 了吗？（Controls / Layouts / Window）
③ 组件内部引用的兄弟组件路径对吗？（子目录要用 "../xxx"）
④ 原来靠"注入参数"的信号处理器改了吗？（onPressed 要用 (mouse) =>）
⑤ Popup 的 parent 挂到 Overlay 了吗？（布局父对象会让它算到坐标外面）
```

## 四、留的坑

- `ThemedComboBox` 内部写死了 `Layout.preferredHeight: 28` 和 `font.pixelSize: 12`，
  将来某处要不同高度就得给它加属性，不能就地改（改一处等于改全部）
- VideoWindow 里还留着：几何记忆、两个缩放把手、文件拖放区、悬停提示条、槽函数（约 600 行）。
  这些要么和窗口强绑定（改 x/y、改宽高），要么依赖窗口自己的函数，拆出去反而要来回传参，**故意不拆**
- MainWindow 里还留着无边框拖动条（整窗一个 MouseArea）和状态行：它们直接用窗口几何，拆出去要来回传参
- `components/` 与 `video/`、`settings/`、`main/` 之间目前没有反向依赖，但子目录引用 `components` 必须写
  `import "../components"`，新增子目录时别忘
- 目录只有 `components/` 一层；等拆到 `video/`、`settings/` 时，子目录之间互相引用要写
  `import "../components"`，这点容易漏
