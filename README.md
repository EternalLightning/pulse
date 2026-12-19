# Pulse

Pulse 是一款 Windows 文件管理器。你可以用多标签和多窗格同时整理几个目录，用拼音或正文查找文件，也可以在同一窗口预览文件、浏览压缩包和运行 PowerShell。

本仓库是由 EternalLightning 维护的独立发行版，基于 jimmgreen 及其贡献者开发的 Pulse。[上游仓库](https://github.com/jimmgreen/pulse) · [来源与许可证](#来源与许可证)

GPT-4 那会儿，我的编程能力还很青涩，写出来的代码常遭人嘲笑。那时我便暗暗发誓：总有一天，我要成为真正的天才程序员。
时过境迁，我的编程水平突飞猛进。曾经困扰我几天的问题，如今片刻便能解决；以前想都不敢想的项目，现在也是信手拈来。
偶尔我也会怀疑：我今天的成就，是否借助了太多外力？
直到今天，我回顾来时的路——从 GPT-4，到 GPT-4o，5.6 Sol；
从 Sonnet，到 Opus，deepseek，Kimi 3.1；
再到如今的 6.3 Astra 持续模式。
我换了一个又一个 AI，编程实力却始终稳步上升。
那一刻，我终于释然了。
工具一直在换，强的却一直是我，原来我早就是天才程序员了。

## 下载

**[下载最新版](https://github.com/EternalLightning/pulse/releases/latest)** · [历史版本](https://github.com/EternalLightning/pulse/releases) · [反馈问题](https://github.com/EternalLightning/pulse/issues)

支持 Windows 10 / 11 x64。发布页的 Assets 提供两种下载。

- **安装包**（`PulseSetup-<版本>.exe`）。需要管理员权限，安装时可选装用于整盘文件名索引的 PulseIndex 服务。
- **免安装包**（`Pulse-<版本>-portable-win-x64.zip`）。完整解压后运行 `Pulse.exe`。

更新时从本仓库发布页下载新版。 [版本说明](docs/releases/) · [Windows 兼容性](docs/windows-compatibility.md)

## 功能示例

截图中的文件和目录均为演示数据。

### 内嵌终端

在窗格标题栏选择「查看 → 终端」，或按默认快捷键 **Ctrl+Shift+F4**，即可在右侧打开 PowerShell。切换文件夹后，终端会在下一个可用提示符进入对应目录。收起面板后可以继续原来的会话。

拖动分隔条可调整宽度。Pulse 会保存这个宽度，所有标签页和窗口共用，重启后也会恢复。

![文件列表右侧的内嵌 PowerShell 终端](docs/images/features/embedded-terminal.png)

### 递归平铺视图

打开一个含有多个子目录的文件夹，在窗格标题栏选择「查看 → 递归平铺视图」。当前目录和各级子目录的文件会汇集到同一列表，可查看文件路径并跨目录选取文件。

<details>
<summary>查看递归平铺截图</summary>

![同一列表中显示多个子目录的文件及其路径](docs/images/features/recursive-flat-view.png)

</details>

### 将剪贴板内容保存为文件

复制一段文字或一张图片，在目标文件夹的空白处右键选择「粘贴为文件…」，输入名称并保存。文字默认以 UTF-8 保存，输入 `笔记` 会得到 `笔记.txt`，也可以直接输入 `笔记.md`。图片自动保存为静态 PNG，输入 `截图` 即可得到 `截图.png`。

该命令随剪贴板内容显示，和「粘贴」共用右键菜单设置。复制文件后仍可按 Ctrl+V 正常粘贴。

遇到同名文件时，选择「改名重试…」，也可以按 F6 后按 Enter。命名框会保留上次的输入，选中可修改的部分。剪贴板内容或目标位置已变化时，需重新发起粘贴。重试不会覆盖同名文件。

### 压缩包浏览与高级压缩

右键单个 ZIP、7z 或 RAR 文件，选择「压缩包 → 打开压缩包」，即可浏览包内目录。也可以直接解压到当前目录或同名文件夹、测试压缩包完整性。支持编辑的压缩包可在浏览时添加或删除文件。

选中文件或文件夹后，右键选择「压缩 → 高级压缩…」，可指定 ZIP 或 7z、压缩级别、密码与分卷大小。文件的 SHA-256 和 CRC-32 可从右键菜单的「校验和」计算。

<details>
<summary>查看压缩包浏览和高级压缩截图</summary>

![Pulse 中的压缩包文件列表](docs/images/features/archive-view.png)

![展开后的 7z 高级压缩选项](docs/images/features/advanced-compression.png)

</details>

### 文件选择窗口接管

在「设置 → 启动与集成」中可分别开启实验性的 Shell 桥接和兼容接管。Shell 桥接用于当前用户的标准打开、保存和选择文件夹对话框。兼容接管默认关闭，开启后可接管前台可识别的 Windows 文件选择窗口。

打开对话框允许多选时，可以跨文件夹保留选中的文件。打开窗口时按住 **Shift** 可跳过接管，也可以在选择器里点击「使用 Windows 对话框」。

<details>
<summary>查看 Pulse 文件选择器截图</summary>

![由 Pulse 接管的 Windows 文件打开对话框](docs/images/features/file-picker-takeover.png)

</details>

## 日常使用

- **双栏比较**。左右分栏后，在布局菜单中选择「比较当前目录」。两栏中间显示按大小和修改时间或逐字节比较的结果。可筛选差异、选中当前栏已确认不同的文件。比较只检查当前层级，同名子目录内的文件需要进入目录再比较。
- **多级排序**。在普通文件夹的详细信息视图中，点击表头设定首要排序列，按住 **Shift** 点击其他列可追加排序条件，再次点选该列可切换方向。表头数字表示优先级，普通点击恢复单列排序。
- **照片视图**。在视图菜单中选择「照片」，图片按原始比例排列。按 **Ctrl** 滚动鼠标滚轮可调整尺寸。可在「设置 → 文件列表」将照片视图设为纯图片目录的默认视图，已单独设置的文件夹保留原布局。
- **垂直标签页**。在「设置 → 标签页与窗口」开启后，标签页独立排列在导航栏左侧，路径和搜索框移至标题栏。窗口较窄时标签列收为图标，窗口高度不足时临时恢复顶部标签栏。
- **操作队列**。同一窗口内，路径互不影响的新建和小型复制任务可提前执行。涉及不同本地卷的独立普通文件复制可同时进行，目录复制、网络路径和存在冲突的任务继续排队。
- **浏览与整理**。每个标签页可保留自己的多窗格布局和位置。左右双栏支持按相对路径联动浏览，目录同步可先预览差异再确认复制。文件夹可分别记住视图、排序和分组，Git 工作区会标记新增、修改等状态。
- **文件名与正文搜索**。通过 PulseIndex 搜索整盘文件名，也可限定文件夹。文件名支持全拼和首字母，正文搜索覆盖文本、代码、PDF 和 Office 文档。按 **Ctrl+Shift+F** 设置筛选条件。全局快速搜索的默认快捷键为 **Alt+Space**。
- **空格预览**。选中文件按空格，可查看排版后的 Markdown、带语法高亮的代码、PDF、Office 文档、图片和视频。「设置 → 快速预览」列出支持的格式。
- **标签与别名**。用颜色标签归类文件和文件夹，在侧栏按标签查看。按 **Shift+F2** 设置可搜索的显示别名。常用目录也可设为路径别名，在地址栏输入 `@work` 或 `@work\子目录` 直接跳转。
- **暂存盘与批量操作**。可跨文件夹和标签页收集复制或剪切的文件，再一次拖到目标位置。暂存两个文本文件后可逐行对比。多选文件时可按行复制路径、文件名或扩展名。
- **界面与工作区**。可切换浅色、深色或跟随系统，调整主题色、Mica、亚克力和壁纸背景。工具栏、首页卡片、侧栏和详细信息列均可配置，设置中的「快捷键」可搜索或修改常用按键。工作区可命名保存并手动恢复。
- **Windows 集成**。可在设置中把 Pulse 设为默认文件管理器，用于打开文件夹、Win+E 和桌面上的「此电脑」。「打开文件所在位置」会在 Pulse 中选中文件。文件右键菜单可显示资源管理器的命令。

## 从源码构建

在 Windows 10 或 11 x64 上安装 Visual Studio 2022 的 x64 C++ 工具、Windows SDK 和 Python 3.10+，在仓库根目录运行。

```powershell
.\build_release.bat
.\build-release\Pulse.exe
```

[贡献指南](CONTRIBUTING.md) · [项目文档](docs/README.md) · [架构说明](docs/architecture.md) · [构建与打包](docs/build-and-package.md) · [发布流程](scripts/RELEASE.md)

## 来源与许可证

Pulse 上游代码和本发行版的项目代码、脚本与文档采用 Apache License 2.0。安装包和免安装包均附带项目许可证、归属声明和第三方许可。 [Apache-2.0 全文](LICENSE) · [发行版归属与修改声明](NOTICE) · [第三方声明](THIRD_PARTY_NOTICES.md)

| 原项目或素材 | 本发行版中的用法 | 许可证与来源 |
| --- | --- | --- |
| jimmgreen/pulse | 文件管理器的上游代码。文件对话框 Shell 桥接、选择器 IPC 和验证逻辑也从上游适配。 | Apache-2.0 · [桥接适配所用提交](https://github.com/jimmgreen/pulse/tree/b32436831a066e18448b2810bef4bf989024fc68) |
| chenzai666/pulse | 原生文件对话框兼容接管。 | Apache-2.0 · [适配所用提交](https://github.com/chenzai666/pulse/tree/fc6dae4a2737c2bc3014972fb24d30219bd7624f) |
| Files Community / Files | 应用图标和部分工具栏、窗格与视图图标。 | 对应素材采用 MIT · [应用图标来源](third_party/files-icon/README.md) · [工具栏图标来源](THIRD_PARTY_NOTICES.md#files-工具栏图标来源) |
| wangwenx190/d2d-mica | 用于自定义背景取样、着色和 Mica 效果的 Direct2D 材质图。 | MIT · [适配说明及版权](third_party/d2d-mica/README.pulse.md) |
| Microsoft Fluent System Icons | 首页和部分工具栏图标。 | MIT · [SVG 来源](assets/fluent/SOURCES.md) · [许可证](assets/fluent/LICENSE) |
| Microsoft OneDrive 产品图标 | 标识检测到的 OneDrive 同步目录。 | Microsoft Fabric Assets License Agreement · [素材及使用范围](assets/microsoft_brand/README.md) · [协议全文](assets/microsoft_brand/LICENSE.pdf) |

拼音数据、SQLite、LumaText、PDFium 和 7-Zip 等组件各自的许可证与分发位置见[第三方声明](THIRD_PARTY_NOTICES.md)。随包提供的 7-Zip 附有对应版本的上游源码归档。 [7-Zip 版本与源码说明](third_party/7zip/README.md)

再分发源码或二进制时，请随附 `LICENSE` 和 `NOTICE` 中的适用归属信息，保留适用的版权、专利、商标与归属声明，并在修改过的文件中标明修改。第三方组件及素材按其各自许可分发，包括 7-Zip 的 LGPL / unRAR 条款和 Microsoft 产品图标的使用协议。Apache-2.0 的贡献条款、商标使用范围和责任限制见许可证原文。
