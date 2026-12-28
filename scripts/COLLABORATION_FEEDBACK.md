# 协作系统反馈

反馈已迁入协作面板的「协作反馈」。在当前看板地址打开 `/#feedback`，按编号定位可用 `/#feedback/CF-013`。新增、补证和复发通过[协作反馈命令](README.md#协作反馈)登记。

```bat
scripts\build.bat feedback list --status open
scripts\build.bat feedback show CF-013
```

CF-001 至 CF-049 及共同验证已迁入[结构化历史归档](collaboration_feedback.json)。当前结论还会应用本机后续修订。原始行号对应迁移前的文件，可用以下命令对照。

```bat
git show 2be8d3edd:scripts/COLLABORATION_FEEDBACK.md
```
