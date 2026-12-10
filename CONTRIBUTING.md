# 参与 Pulse 开发

## 开发构建

需要 Windows 10 或 11 x64、Visual Studio 2022 的 x64 C++ 工具、Windows SDK 和 Python 3.10+。在仓库根目录运行，构建脚本会初始化 MSVC 并准备固定版本的 CMake 和 Ninja。

```powershell
.\scripts\build.ps1 -BuildDir build-dev -Targets pulse -Parallel 8 -Configure -CMakeArgs @(
    '-DCMAKE_BUILD_TYPE=RelWithDebInfo',
    '-DCMAKE_TRY_COMPILE_CONFIGURATION=Release',
    '-DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded'
)
```

首次配置后，复用 `build-dev`，去掉 `-Configure` 和 `-CMakeArgs`，按改动指定目标。日常开发、安装包、便携包和发布各有对应入口。 [构建与打包](docs/build-and-package.md) · [发布流程](scripts/RELEASE.md)

## 从哪里改

- 查模块归属、线程和进程边界，先看[架构说明](docs/architecture.md)。
- 改 C++、资源或构建目标，遵循[代码规范](docs/coding-standards.md)。界面改动还要查[UI 规范](docs/ui-style-guide.md)。
- 改动外部行为、模块职责或维护命令时，更新对应主题的文档。 [文档入口](docs/README.md)

## 验证和提交

- 优先构建受影响的目标，运行对应的定向夹具。用独立测试目录和配置，避免影响实际文件和偏好。需要新回归时，让用例覆盖本次缺陷或新的边界。 [定向测试入口](docs/build-and-package.md#日常增量构建与定向验证)
- 问题报告应写明 Pulse 版本、Windows 版本、复现步骤、预期与实际结果。提供日志或截图时，删去个人路径和敏感内容。
- 提交标题用动词写清模块和变更，例如 `preview: decode UTF-16 BE text`。PR 说明用户可见变化、风险与实际验证结果。涉及界面时，有条件可附前后截图。

[AGENTS.md](AGENTS.md) 记录自动化协作者的执行约定。
