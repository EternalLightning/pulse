# Repository Guidelines

## 工作范围与执行方式

- 以用户当前请求和本次改动为边界，保留已有未提交修改，不顺手重构或修复无关问题。
- 简单修改、构建和已有命令验证直接完成，不启动子代理。仅在复杂工作存在可独立并行的明确子任务时使用代理。
- 子代理使用 `fork_turns="none"` 或等效的不继承上下文选项；工作包只包含目标、目录、相关文件或符号、修改边界、约束和验收条件。禁止递归委派，返修复用原代理，主代理不重复执行已委派工作。
- 优先用 `rg` 定位，再读取必要代码段；审查从本次 diff 和验证结果开始，避免重复全面扫描。工具输出保留结论和诊断所需内容。
- 完成后简要汇报改动、实际验证结果和未解决问题；不要把编译成功等同于功能验证通过。

## Project Structure & Module Organization

Pulse is a Windows C++20 file manager using Win32, Direct2D, and DirectComposition:

- `src/app/` owns state, navigation, preferences, and the main window; `src/ui/` owns rendering, layouts, Fluent controls, thumbnails, and drag/drop.
- `src/fs/` and `src/ops/` provide directory snapshots and asynchronous operations.
- `src/index/`, `src/preview_host/`, and `src/shell_host/` isolate search, previews, and Shell COM; protocols live in `src/ipc/`.
- `src/bench/` contains benchmarks/tests, `assets/` contains SVGs, and `bench_data/` contains generated fixtures.

Keep implementation inside the owning module. Do not move blocking filesystem, preview-provider, or Shell work onto the UI thread.

See [architecture](docs/architecture.md) for process boundaries and ownership, [coding standards](docs/coding-standards.md) for C++ conventions, and [contributing](CONTRIBUTING.md) for the development workflow.

Split features into focused `.h/.cpp` files instead of growing unrelated logic in `app_main.cpp` or another catch-all. Reuse existing models, helpers, controls, layout primitives, and tokens. Keep interaction, spacing, colors, states, and naming consistent.

## Build, Test, and Development Commands

日常使用独立的 `build-dev`，由 `scripts/build.ps1` 初始化 x64 MSVC、CMake 和 Ninja。首次构建或需要重新配置时运行：

```powershell
.\scripts\build.ps1 -BuildDir build-dev -Targets pulse -Parallel 8 -Configure -CMakeArgs @(
    '-DCMAKE_BUILD_TYPE=RelWithDebInfo',
    '-DCMAKE_TRY_COMPILE_CONFIGURATION=Release',
    '-DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded'
)
```

后续复用同一目录和缓存，只构建受影响的目标。例如主程序用 `.\scripts\build.ps1 -BuildDir build-dev -Targets pulse -Parallel 8`。此配置保留 `/O2` 和调试符号，允许增量链接。日常构建无需重复配置或清理缓存；同一目录一次只运行一个构建。需要验证 Shell 接管或文件操作时，使用中完整性测试宿主和隔离夹具；若构建产物带低完整性标签，复制匹配的测试程序及其依赖到中完整性目录，核对哈希和进程完整性后再复测。

正式交付使用独立的 `build-release`（Ninja、Release、`/MT`、`PULSE_WITH_SELFTEST=OFF`）。`build_release.bat` 构建六个生产程序及其依赖。`pulse` 目标依赖全部五个辅助程序。

Both batch scripts take the build directory as their second argument, e.g. `.\build_release.bat "" build-custom`. `/clean` refreshes and cleans a Ninja directory; an existing NMake cache is rejected even with `/clean`. For optional embedded selftests, use a separate directory with `-DPULSE_WITH_SELFTEST=ON`, select relevant cases and explicitly wait for the process to exit. Rebuild production with selftests disabled before packaging.

`build_installer.bat` builds Release, checks versions, filenames, selftest markers and MSVC runtime dependencies, then compiles `dist\PulseSetup-<version>.exe` with Inno Setup 6 using `installer/PulseSetup.iss`. `/skipbuild build-release` reuses existing binaries without checking source freshness. `pwsh -NoProfile -File scripts/package_portable.ps1 -BuildDir build-release` separately packages the existing payload as `dist\Pulse-<version>-portable-win-x64.zip` (PowerShell 7.2+). Back up same-version artifacts when needed; packaging overwrites them without automatic backup.

Use `scripts/verify_release_artifacts.ps1` with an explicit `-BuildDir` to compare ZIP contents to their sources and record installer identity. It does not validate installer contents or installation behavior. Building, packaging, replacing an installed copy and publishing are separate operations. Current commands and CI/signing limitations are documented in [docs/build-and-package.md](docs/build-and-package.md) and [scripts/RELEASE.md](scripts/RELEASE.md).

发布时核对 `version.txt`、`docs/releases/<version>.md` 和对应的 `v<version>` 标签。安装包与便携包使用同一次生产构建，校验通过后按发布指南交给 GitHub Actions，或使用 `scripts/publish_release.ps1` 发布本地已校验产物。最后核对公开 Release 的版本和两个附件的 SHA-256。

The installer requires admin, optionally registers and starts the `PulseIndex` service for full-disk MFT/USN indexing, and removes it on uninstall. Extracting the portable ZIP does not register the service; preferences, caches and logs remain in user application-data directories. Crash logs live in `%LOCALAPPDATA%\Pulse` (`pulse_crash.log`, `pulse_shell_host.log`) so installed copies under Program Files can write them.

## Coding Style & Naming Conventions

Use four-space indentation, same-line braces, and comments only for non-obvious behavior. Use `PascalCase` for types/functions, `snake_case` for data, and lowercase namespaces. Prefer RAII, immutable values, generation cancellation, and existing helpers. `/W4`, `/permissive-`, `/utf-8`, and C++20 are enabled; new warnings are defects.

## UI 动效与滚动规则

- 文字按钮与菜单项需要后续选择、输入或确认才能完成操作时，以 Unicode `…` 结尾；立即执行、导航、打开设置/属性/帮助等窗口的命令不因打开窗口而加省略号。文案、测量和绘制保持一致，不把主动省略号当作截断，也不重复追加；详细边界见 [UI 规范](docs/ui-style-guide.md)。
- 新增或修改 UI 前，阅读并遵守 [UI 规范](docs/ui-style-guide.md)，尤其第 8 节；[动画与性能记录](docs/animation-transitions.md)用于实现背景和验证边界，历史参数不能覆盖当前公共实现。
- 同类交互复用同一套运动模型、控件及调度：普通列表滚动使用 `ui::SmoothScroll`，主窗口接入现有帧循环，独立窗口复用 `ui::EditFrameScheduler`；下拉、右键及子菜单复用 `FluentMenu`，模态弹窗复用 `dialog_lifecycle`，不要在业务窗口另写插值、缓动曲线或固定帧率循环。
- 滚轮（含高精度、多刻度）、方向键、PageUp/PageDown、Home/End 和焦点显露导致的滚动都必须覆盖；连续输入和反向输入从当前可见状态重新定向。直接拖动滚动条、定位或恢复状态跟手落位，并取消旧惯性；内容或视口变化后重新限制范围。
- 动画使用实际经过时间推进，时长与曲线沿用所属交互的公共规格，不把所有交互强行设为同一时长。仅在活动期间请求下一帧；结束、关闭、隐藏或失去所属内容时取消调度，保留已有调度失败回退；禁止 `Sleep` 阻塞消息分发。
- 遵守系统减少动画及高对比度策略；禁用时直接显示最终状态。文字、图标、底框、原生 EDIT 和子窗口必须共享所属表面的进退场进度，避免文字提前出现、关闭时残留或两层文字叠影。
- 绘制、裁剪、命中和拖放位置使用同一当前几何，逻辑选择及命令响应不等待动画结束。按本次影响范围检查中间态、快速连续/反向输入、边界和收敛停止；截图或编译成功不能单独证明连续滚动流畅，不默认扩大成完整回归。

## Testing Guidelines

Tests are custom `[PASS]/[FAIL]` executables. Put preview cases in `src/bench/preview_test_main.cpp`, operation cases in `src/bench/ops_test_main.cpp`, and model cases in `src/app/selftest_1b2.cpp`. Cover success, cancellation, stale results, UNC/long paths, and cleanup only as relevant to the change. Keep fixtures in `bench_data/`; use isolated fixtures and do not modify the user's files or preferences for testing.

新增回归用例应复现本次 bug 或验证关键边界，不为低风险改动机械增加测试。测试失败时保留错误信息，区分本次回归、既有问题和环境限制；未经验证不推断根因。不为得到通过结果擅自删除或弱化测试；用户明确要求删除时，同时清理仅为该测试服务的代码，避免留下依赖旧数据的虚假通过。

## Production-Ready Verification

默认按本次改动的影响范围验证，禁止每次修复新 bug 都重跑全部历史测试：

- 只构建受影响的目标，只运行与本次 bug 及其直接依赖相关的测试；不默认运行 `build_release.bat`、完整 `pulse.exe --selftest` 或所有测试程序。
- 优先使用测试筛选或独立测试目标。相关用例无法单独运行时，使用最小可行的定向验证并说明限制，不因测试打包在一起就自动运行完整套件。
- 只有公共底层改动有证据影响多个模块、影响范围经定向检查后仍无法可靠界定，或用户明确要求时，才扩大测试范围；运行前说明具体原因和拟增加的检查，优先扩到受影响模块，不直接跳到完整回归。完整回归不是每次修复的完成条件。
- 相关检查通过后停止验证；仅在后续改动、新失败或未解决的相关风险出现时重跑受影响的检查。不因无关历史失败自动扩展修复范围。
- 纯文档或规则修改只检查内容和差异，不构建、不运行功能测试。

Verify both function and design within this scope; do not stop at a successful compile for functional changes. Fix regressions caused by the current change and repeat the affected checks. Exercise loading, empty, error, cancellation, rapid-switching, theme, DPI, and narrow-layout states only when relevant. Do not approve visible UI changes with clipping, overlap, inconsistent controls, or unexplained fallback behavior. Report the checks actually run and any relevant verification limits; do not describe skipped or deleted tests as passed.

Avoid unnecessary secondary labels and descriptions. Let the layout do the explaining

## Commit & Pull Request Guidelines

Use imperative, scoped commit subjects such as `preview: decode UTF-16 BE text`. When a pull request is requested, explain behavior and risk, list actual test results, and link issues when available. For visible UI changes, include before/after screenshots when capture is available; otherwise disclose the visual verification limit. Do not expand testing solely to fill a PR template.
