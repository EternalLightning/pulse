# Pulse 架构

Pulse 是 Win32 文件管理器。主窗口负责会话、交互与显示，进程内后台任务负责目录枚举等工作。索引、文件预览、Shell COM 和集成工作各有独立入口。

## 生产入口

| 构建目标 | 载荷 | 职责和源码入口 |
| --- | --- | --- |
| `pulse` | `Pulse.exe` | 主窗口、导航、交互和状态编排。 [app_main.cpp](../src/app/app_main.cpp) |
| `pulse_shell` | `Pulse.Shell.exe` | Shell 菜单查询与调用、打开文件、复制移动与回收等系统操作。 [Shell 宿主](../src/shell_host/) |
| `pulse_index` | `Pulse.Index.exe` | 索引、文件名查询及正文搜索，可作为会话辅助程序或服务运行。 [index_host.cpp](../src/index/index_host.cpp) |
| `pulse_document` | `Pulse.Document.exe` | 在独立进程提取正文，供索引侧调用。 [document_host_main.cpp](../src/index/document_host_main.cpp) |
| `pulse_preview` | `Pulse.Preview.exe` | 缩略图解码与 Shell 提供程序隔离。 [预览宿主](../src/preview_host/) |
| `pulse_integration` | `Pulse.Integration.exe` | 系统菜单集成的注册辅助程序。 [集成入口](../src/integration_host/main.cpp) |
| `pulse_dialog_bridge` | `Pulse.DialogBridge.dll` | 文件对话框接管的 COM 客户端桥接。 [构建模块](../cmake/PulseDialogBridge.cmake) · [桥接源码](../src/shell_bridge/) |

## 模块归属

| 目录 | 所属实现 |
| --- | --- |
| [`src/app`](../src/app/) | 主窗口和应用级会话、导航、命令、偏好、各接口的编排。 `AppCore` 保存窗口共享状态，`AppState` 保存窗口及其生命周期状态。 |
| [`src/ui`](../src/ui/) | Direct2D、DirectComposition、视图模型、几何、命中、控件、动效和交互表面。 |
| [`src/model`](../src/model/) | 排序、筛选、位置目录等领域数据与规则，以及共享的轻量类型。 |
| [`src/fs`](../src/fs/) | 目录快照、枚举、监视、设备和路径访问。 |
| [`src/ops`](../src/ops/) | 文件操作的调度、取消、结果与撤销，归档、剪贴板等文件管理能力。 |
| [`src/index`](../src/index/) | 索引存储、查询及进程客户端；文件名或正文提取的入口可在上表找到。 |
| [`src/ipc`](../src/ipc/) | 进程间协议、编解码和若干具体客户端。变更协议时同步核对发送方和接收方。 |
| [`src/common`](../src/common/) | 多模块共用的资源管理、路径、字符串、文件与系统工具。 |
| [`src/bench`](../src/bench/) | 测试与基准源码。测试生成的文件和日志放入 `bench_data` 或构建目录内的隔离夹具。 |

## 请求如何发布到界面

以目录导航为例，应用为目标标签页发起带世代号的枚举。后台完成后，`PostWorkerResult` 把结果入队并唤醒 UI。UI 线程在 `ApplyWorkerResult` 校验路径、排序和请求世代，更新当前快照，然后由渲染器消费视图模型。新的异步功能复用这一类所有权与取消规则。 [任务调度](../src/app/app_worker.cpp) · [回投入口](../src/app/app_runtime.cpp) · [目录结果应用](../src/app/app_navigation.cpp)

耗时文件访问、预览提供程序和 Shell COM 调用留在所属后台线程或宿主。UI 线程持有窗口和可视状态，后台交付结果快照。接收端确认窗口、标签或请求还有效，再把结果应用到当前状态。

`AppState` 持有文件操作窗口、操作中心、文本比较窗口和 Git 状态监听器。它们的完整类型只在状态对象的构造与析构实现和实际调用处使用。导航和窗口转移的接口头可单独包含，调用方在访问窗口状态时才包含 `app_state.h`。 [状态生命周期](../src/app/app_state.cpp) · [导航接口](../src/app/app_navigation.h) · [窗口转移接口](../src/app/tab_transfer.h)

文件冲突提示接收不可变的待确认项目，返回单项选择或逐行选择。主窗口和内置选择器各自把选择提交给拥有操作的管理器，由该管理器校验冲突令牌。 [冲突提示](../src/ui/file_conflict_prompt.h) · [主窗口入口](../src/app/app_ops_ui.cpp) · [文件选择器入口](../src/ui/file_picker_dialog.cpp)

查询语法、文件类型词表和拼音匹配由 `pulse_search_language` 提供，源码归属 `src/model`。列表过滤、名称高亮和索引引擎共用同一套匹配规则。现有 `pulse::index` 查询符号沿用原命名，索引存储、查询执行和进程客户端仍由索引模块负责。 [查询语法](../src/model/search_expression.h) · [词表](../src/model/search_kinds.h) · [拼音匹配](../src/model/filename_pinyin.h)

## 文件操作如何排队

每个 [OpsManager](../src/ops/ops_manager.cpp) 最多同时运行两个文件任务。普通复制优先交给传输线程，另一条线程可处理独立的新建、普通单文件删除和重命名。两次复制并行仍限于所涉本地卷互不重叠的普通文件复制。同卷大批传输可能争用磁盘，相关取舍可参考 [Directory Opus 的复制队列说明](https://docs.dopus.com/doku.php?id=file_operations:copying_moving_and_deleting_files:copy_queues)。

[调度器](../src/ops/operation_scheduler.cpp) 最多查看 8 项（含正在执行的复制），每项最多让行 4 次。短操作要同时避开复制源、目标及准备越过的所有任务。重命名保留整个父目录，防止冲突处理时改名越界。移动、撤销、恢复、重试及无法确认路径的任务会停止向后查找。暂停复制保留路径占用。

判断路径重叠时，工作线程用[句柄解析最终路径和卷 GUID](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-getfinalpathnamebyhandlew)。[硬链接](https://learn.microsoft.com/en-us/windows/win32/fileio/hard-links-and-junctions)让同一文件拥有多个路径，因此多链接文件的删除和重命名按队列顺序执行。调度检查只决定执行顺序，执行阶段仍需原有的身份校验和用户确认。

用 `pulse_ops_test --filter scheduler-routing` 检查让行、冲突、去重和关闭。用 `--filter scheduler` 验证包括 Shell 实际操作在内的流程，设置 `PULSE_TEST_SCHEDULER_PEER` 为另一本地固定卷上的夹具目录可覆盖双卷场景。

## 新依赖放在哪里

- `app` 把具体的导航、文件操作和搜索能力接进窗口。公共 UI 接收渲染数据或回调。`pulse_ui_dependency_check` 检查 `ui` 直接或间接包含 `app` 的情况。 [检查脚本](../tools/check_ui_dependencies.py)
- 构建环境有 Python 时，同一目标还会运行 [UI 源码检查](../tools/check_ui_rules.py)。检查覆盖 `src/ui` 和 `src/app` 的生产代码，识别绘制函数中直接调用的常见阻塞 API、固定短周期定时器、私有缓动函数、重复控件、硬编码颜色和部分分辨率或程序名特判。
- [已有代码计数](../tools/ui_rule_limits.json) 以 `dd410d9` 为基线，按文件和规则分别统计。新文件默认不允许命中。历史命中减少时应同步调低计数。文件超过 2,000 行会提示复查，已有大文件按基线行数向上取整到 250 行，提示不阻塞构建。规则按源码模式匹配，无法跟踪间接调用或识别同一文件内的一增一减。修改规则后运行 `python tools/test_check_ui_rules.py` 和 `python tools/check_ui_rules.py`，涉及 UI 行为的改动仍需实测。
- 跨宿主只共享双方需要的协议或基础数据。调用界面只需要状态或结果时，包含对应的小头文件。一个类型跟随其语义归属，例如图像打开的可见文件顺序和排序描述放在 `model/image_open_context.h`。
- CMake 用已有目标表达源码和链接关系。根 [CMakeLists.txt](../CMakeLists.txt) 负责主要目标与产物关系，文件对话框桥接和可选整应用夹具分别从 [PulseDialogBridge.cmake](../cmake/PulseDialogBridge.cmake) 和 [PulseApplicationFixtures.cmake](../cmake/PulseApplicationFixtures.cmake) 进入。

## 整应用夹具

`pulse_application_objects` 编译主窗口应用及其资源，`pulse_application_config` 提供共享的编译定义、包含路径和链接依赖。生产程序和普通整应用夹具链接同一批对象文件，夹具只额外编译自身测试入口。生产程序目标另外负责六个生产程序的构建关系和运行时资源复制。

目录契约、权限提示和文件夹大小缓存夹具在应用代码上启用各自的测试宏，因此使用同一源文件集合与共享配置分别编译。全局搜索窗口夹具直接包含对应实现来检查内部状态，链接时从共享对象中排除该实现。正文搜索进度夹具可独立开启，使用普通的共享对象接入方式。 [夹具构建定义](../cmake/PulseApplicationFixtures.cmake)

调整前的依赖与待观察项见[模块耦合审查](audit/2026-12-10-coupling.md)。
