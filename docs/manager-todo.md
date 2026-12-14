# Manager 门面 TODO

> 模块：Manager 门面（`manager`、`detail::producer_registry` 持有、coordinator 管理、acquire/观察/recipe 提交）
>
> 设计见 [manager-design.md](manager-design.md)；实现现状见 [manager-module.md](manager-module.md)。
>
> 优先级：**P1** 主线/正确性；**P2** 优化/按需。已完成项不在此列出。

## P1：生命周期与调度边界

### M1 manager 与 scheduler 生命周期的边界测试

- **现状**：coordinator 惰性创建 `task_scope`；`scheduler::close()` 会关闭/join 子 scope；文档声明 manager 可在 scheduler 对象之后析构，但不得与 `close()` 并发。现有测试覆盖“manager 析构取消 in-flight job”，没有覆盖“先 close scheduler，再析构 manager”。
- **要做**：
  - 增加测试：manager 先构造、提交 job、`default_scheduler().close()`、再析构 manager；确认不挂起/不崩溃；
  - 增加测试：scheduler 未初始化时 acquire/upsert 的 handle 返回 `not_initialized` 错误码（若测试框架允许单独构造 scheduler 生命周期）；
  - 明确禁止矩阵：manager 析构 vs `close()` 并发、worker 线程上析构。
- **验收**：生命周期测试进入常规 ctest；文档与 `resource/AGENTS.md` 一致。

### M2 acquire 的 plan 派生成本

- **现状**：`manager::acquire` 在调用线程上 `coordinator::pump()`，pump 持 state shared lock 派生 acquire plan；大图/大批量可能卡帧。
- **要做**：profile 批量 acquire（不同 URI 数、图规模）；若成本显著，评估分块同步 API 或轻量 acquire-only 快速路径；不要引入 async acquire。
- **验收**：有 benchmark/测量数据；不破坏“需求登记同步”的契约。

### M3 批量 acquire 的分块 API

- **现状**：`acquire(span)` 为全部唯一 URI 建 lease，并提交一个 acquire request（单失败域）。
- **要做**：若 M2 显示需要，增加同步分块 API（例如按 N 个 URI 一批），明确跨块失败语义与 lease 合并方式。
- **验收**：分块不改变“每个 URI 一条需求”的不变量；失败不会静默丢失块。

### M4 acquire 异常路径的 lease 一致性

- **现状**：单/批量 acquire 在创建 slot、lease 节点或 request 分配失败时抛异常；已取得的 demand 引用由局部 lease 析构释放，但新建的 slot 留在 map 中（0 demand）。
- **要做**：补充测试与文档：异常后 `asset_contains` 可能为 true、`asset_use_count` 为 0；明确这是接受的中间状态（等待 reaping）还是需要回滚。
- **验收**：异常注入测试；与 [asset-todo.md](asset-todo.md) 的 reaping 语义一致。

## P2：API 与可观测性

### M5 recipe 查询/编辑 API

- **现状**：只有 `spawn_upsert_recipe`/acquire/get；没有 recipe 查询、按 URI 删除、列出依赖等 API。
- **要做**：按需求增加，不暴露 graph；定义查询结果的所有权/快照语义；删除/修改需要与 stage/source removal（[recipe-todo.md](recipe-todo.md)）对齐。
- **验收**：API 不泄漏 detail 类型；并发语义与 state 锁一致；有跨模块用例。

### M6 manager 级诊断指标

- **现状**：只有 `asset_count`/`asset_use_count`/`asset_generation`。
- **要做**：评估 queue depth、active jobs、acquire 次数/耗时、commit 次数/generation 步进、失败分类等诊断接口；可先内部，再决定是否公开。
- **验收**：指标不改变热路径语义；字段文档化；与 [load-todo.md](load-todo.md) 的可观测性统一。

### M7 generation 与 get 的一致性辅助

- **现状**：`asset_generation()` 无锁读；随后 `get()` 可能看到不同版本。强一致要用 range `get` 的 out 参数。
- **要做**：评估是否需要 `get` 返回 `(value, generation)` 的轻量结构，或文档/示例强调现有用法；避免新增重复 API。
- **验收**：调用方能明确获得同一版本的 value+generation；不破坏现有 `get`。

### M8 文档与 AGENTS 同步

- **现状**：`README.md` 与 `resource/AGENTS.md` 已改为指向新的模块化文档集；旧的 `resource_model.md`/`todo.md`/`uri.md` 已删除。
- **要做**：每次 manager API/锁语义变化后同步 `manager-design.md`/`manager-module.md`、`README.md`、`resource/AGENTS.md`、工作区根 `CLAUDE.md`；删除过期描述。
- **验收**：文档链接有效；仓库中不再出现指向旧文件的链接。

## 测试补充

- manager 析构与 `scheduler::close()` 的顺序组合（M1）。
- acquire 异常注入后的 slot/lease 状态（M4）。
- 大批量 acquire 的耗时/内存（M2/M3）。
- recipe 查询/编辑 API 的并发用例（M5，依赖实现）。
