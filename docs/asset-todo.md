# 资产模型 TODO

> 模块：资产模型（`asset_data`、`version`、`asset_slot`/`asset_slot_set`、`asset_lease`、`asset_set`/`snapshot`）
>
> 设计见 [asset-design.md](asset-design.md)；实现现状见 [asset-module.md](asset-module.md)。
>
> 优先级：**P0** 阻塞后续主线；**P1** 功能/正确性；**P2** 优化或按需。已完成项不在本文件出现。

## P1：正确性与生命周期

### A1 零需求 asset-data reaping

- **现状**：lease 析构/erase 只做原子减；slot 和 data 永不回收。`manager::asset_use_count(uri) == 0` 没有任何后续动作。
- **要做**：
  - 在 manager 的写锁路径（update pass 或独立 reaping pass）释放 `use_count == 0` 的 `asset_slot::data_`，并按策略从 `asset_slot_set` 移除 slot；
  - 处理并发：reaping 与 acquire/lease 构造、get、commit 的竞争；slot 必须由 shared_ptr 保持，不能出现悬空；
  - 明确“移除 slot 后 `asset_contains`/`asset_use_count` 的行为”；
  - 与 generation 的关系：reaping 是否推进 generation（建议不推进，除非卸载对读者可见）。
- **验收**：lease 释放后重新 acquire 能重新加载；使用中的 data 不会被误删；长运行内存不持续增长；并发测试覆盖 acquire/释放/commit 交错。
- **依赖**：manager 写锁编排；可能与卸载（A2）合并设计。

### A2 卸载（`publish(null)`）语义

- **现状**：`asset_slot_set::publish(uri, nullptr)` 支持 null，但 manager/coordinator 没有主动卸载路径；`asset_set::update` 的 null 清值分支只有单测覆盖。
- **要做**：
  - 定义卸载的触发条件（reaping？recipe 删除？显式 API？）；
  - 明确 generation 推进时机、`get`/`compute_updates` 的可见性、旧值 `shared_ptr` 的存活语义；
  - 决定 `asset_set` 在收到 null diff 时是否保留 URI（当前设计：保留键、清值）。
- **验收**：真实 manager 上可触发卸载；`get` 返回 null、`asset_set` 清值；旧 snapshot 仍可用；generation 语义有测试。
- **依赖**：A1。

### A3 manual asset 的 value identity

- **现状**：manual asset 没有 graph-local recipe revision（revision 属于 recipe node）；未来 cache/dataflow 无法仅凭 revision 判断两个 manual 值是否内容等价。
- **要做**：选择稳定 content token/value id、进程内不可变约束，或显式“manual 总是不同版本”的保守语义；与 recipe revision 的边界对齐（manual asset 不进入 recipe graph）。
- **验收**：manual dependency 在 dataflow 冲突和 cache 复用上的行为有测试与文档；不把 recipe revision 误用为 manual asset 身份。

### A4 `asset_set::update` 的异常保证

- **现状**：逐个 `insert_or_assign`，分配失败时 map 可能部分更新、generation 不推进；仅 basic guarantee。
- **要做**：决定是否提供强保证（先构造新 map/预分配，再 swap），或明确接受 basic guarantee 并测试失败注入。
- **验收**：文档、测试与实现一致；调用方能区分“部分更新”吗（若不能，需说明）。

### A5 需求缩减 API

- **现状**：`asset_lease::erase` 提供底层能力；`asset_set` 没有公开“缩小需求集合”的 API（只增不减）。
- **要做**：评估 asset_set 是否需要 `release(uri/span)`；若需要，定义对 lease、map、snapshot 的影响；若不需要，在文档中明确。
- **验收**：需求有明确使用场景；不破坏 `loaded_count + missing_count == acquired_count` 不变量。

## P2：性能与可观测性

### A6 pin 成本优化

- **现状**：每次 `pin()` 复制整张 map（O(n) 节点分配 + shared_ptr 计数）。
- **要做**：评估双缓冲/共享 map 的写时复制快照，或“只有 update 后才需要新快照”的缓存策略；保持 snapshot 不可变与并发只读安全。
- **验收**：大集合 benchmark 有收益；snapshot 语义不变。

### A7 增量 loaded/missing 计数

- **现状**：`asset_set::update` 每次 O(n) 遍历计算 loaded/missing。
- **要做**：维护增量计数，使统计为 O(changed)；需要处理 null 清值、重复键、异常路径。
- **验收**：计数与全量遍历一致；更新路径复杂度下降。

### A8 批量 acquire 分配成本

- **现状**：批量 acquire 为每个唯一 URI 分配 lease 节点；超大 N 可能卡帧。
- **要做**：profile 批量 acquire；必要时增加同步分块 API（不要加 async acquire）。
- **验收**：有数据支撑；分块 API 保持同步需求登记语义。

### A9 per-asset 变更原因 / removed 列表

- **现状**：`compute_updates` 只返回 `updated` map；null 表示当前无数据；没有 per-URI 变更原因。
- **要做**：评估是否需要 `removed` 列表或变更原因；若需要，定义与指针身份 diff 的关系。
- **验收**：调用方无需二次查询；不引入每值版本字段。

### A10 回收/需求指标

- **要做**：slot 数、demand 分布、零需求 slot 数、pin 次数/复制量等诊断指标。
- **验收**：指标不影响热路径；与 [load-todo.md](load-todo.md) 的可观测性字段统一。

## 待定决策

| # | 决策 | 选项/建议 |
| --- | --- | --- |
| 1 | `asset_data` 与 instance | 决定 `asset_data` 是 terminal instance 的 payload，还是保留兼容层；先定迁移路径（与 [load-todo.md](load-todo.md) any_value 决策联动） |
| 2 | reaping 策略 | 立即释放 data 还是延迟/批量；是否移除 slot；是否推进 generation |
| 3 | manual asset identity | 稳定 token / 内容身份 / “总是不同版本” |

## 测试补充

- lease 释放后重新 acquire、零需求 slot 的 reaping（依赖 A1）。
- manual asset identity（依赖 A3）。
- update 失败注入与部分更新语义（依赖 A4）。
- 大集合 pin/update 的 benchmark（依赖 A6/A7）。
- 与 load/manager 的并发交错：acquire、lease 析构、commit、reaping。
