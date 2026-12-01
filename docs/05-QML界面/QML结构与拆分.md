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

## 四、留的坑

- `ThemedComboBox` 内部写死了 `Layout.preferredHeight: 28` 和 `font.pixelSize: 12`，
  将来某处要不同高度就得给它加属性，不能就地改（改一处等于改全部）
- 第二步到第四步（拆 VideoWindow / SettingsWindow / MainWindow 的分块）还没做，
  计划见本文第二节
- 目录只有 `components/` 一层；等拆到 `video/`、`settings/` 时，子目录之间互相引用要写
  `import "../components"`，这点容易漏
