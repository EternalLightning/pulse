# Pulse 文档

## 开发与交付

| 要做的事 | 入口 |
| --- | --- |
| 查看优化顺序、验收条件和后续功能 | [Pulse 优化与开发计划](optimization-plan.md) |
| 配置开发环境、提交改动 | [贡献指南](../CONTRIBUTING.md) |
| 确定代码放在哪、依赖如何走 | [架构说明](architecture.md) · [代码规范](coding-standards.md) |
| 构建、定向测试、打包 | [构建与打包](build-and-package.md) · [运行库与打包](static-runtime-packaging.md) |
| 发布、签名和核验附件 | [发布流程](../scripts/RELEASE.md) · [版本说明](releases/) |
| 核对 Windows 版本与能力 | [Windows 兼容性](windows-compatibility.md) |

## 功能实现

| 模块 | 资料 |
| --- | --- |
| 界面 | [UI 规范](ui-style-guide.md) · [动画与性能记录](animation-transitions.md) · [LumaText 覆盖](lumatext-coverage.md) · [设计参考](design-references/) |
| 文件列表 | [栏内过滤与搜索高亮](filter-search-interaction.md) · [文件夹大小](folder-size-tiles.md) · [文件夹最近变化](folder-change-tracking.md) |
| 索引与预览 | [索引存储与迁移](index-migration.md) · [Office 与 PDF 正文索引](office-content-index.md) · [系统预览处理器跟随窗口](preview-overlay-follow.md) |

## 审查与验证

- [模块耦合审查](audit/2026-12-10-coupling.md)记录当前源码的依赖测量、具体问题和整理顺序。
- [审查档案](audit/README.md)收录按当时源码和环境得出的结论。 [历史维护摘要](history-summary.md)
- [验证记录](validation/README.md)按日期标明已执行的检查和环境限制。
