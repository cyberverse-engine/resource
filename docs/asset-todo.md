# 资产模型 TODO

> 状态：`asset_data`、legacy slot 双表及其 query/diff API 已删除。以下是迁移后
> 仍有效的后续项；已完成项不再列出。

## P1：正确性与生命周期

### A1 slot-table 回收与 generation

- **现状**：最后 anchor owner 释放入队；`manager::pin()`/`reap_pending()` 回收。
  URI slot 保留身份并清空当前版本，bindless slot 被移除。
- **要做**：验证大量 slot 的回收成本、release 队列顺序和并发 pin/request 交错；
  明确 generation 是否需要对上层提供非废弃的聚合观察入口。
- **验收**：有并发交错测试和 release/代际断言；不恢复 `asset_generation()` 旧 API。

### A2 reload/卸载与旧版本

- **现状**：当前版本替换不修改旧版本；失败 reload 保留旧版本由 snapshot/handle
  读取。没有强制 reload 入口。
- **要做**：定义 reload 请求、旧版本保留和加载失败后的重试策略。
- **验收**：reload 计划/取消/失败/旧 snapshot 测试。

### A3 bindless 资源身份

- **现状**：bindless anchor 是进程内唯一 slot；publish 每次产生新 owner。
- **要做**：确认 bindless 资源是否需要内容身份、稳定 token 或“总是新版本”策略。
- **验收**：明确契约并补充 snapshot/共享句柄测试。

## P2：性能与可观测性

### A4 load handle 诊断与批量成本

- **现状**：`load_handle_type` 只报告本次请求的 status/progress/expected 结果；
  `loading_handle` 已删除，anchor 统计是调用时刻的 `anchor_statistics` 快照。
- **要做**：评估是否需要每 URI/阶段诊断或错误聚合；评估大批量 `spawn_load()` 的
  plan/claims/commit 成本，必要时增加分块或更细观测。
- **验收**：不把观察句柄变成 content handle 或 demand 来源；大数据集 benchmark。

### A5 跨模块消费统一

- **现状**：render-core 绑定使用 shared_owner；其他模块按各自快照/lease 使用。
- **要做**：明确 snapshot、shared_handle 和 GPU lease 的统一保留规则，避免重复
  持有或生命周期误解。
- **验收**：跨模块文档与集成测试。

## 待定决策

- reload/intermediate cache 是否需要 owner-only 计划中的显式记录；
- 多失败域/部分成功是否在 resource 层支持（当前保持单 all-or-none）；
- prepared frame state 是否继续由上层持有和原子切换。

## 测试补充

- 大规模 anchor/pin 并发；
- load handle 在失败/取消/部分 URI 不可用时的行为；
- 回收与 request/commit 的交错；
- load handle 多线程查询及进度单调性。
