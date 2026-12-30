# Manager 门面 TODO

> 状态：公开 `acquire`、generic/range get 和 legacy asset-data 观察 API 已删除；
> anchor/prefetch 通过 `anchor_statistics`/`stats()` 统计当前资源，通过
> `load_handle_type` 观察加载请求。以下为迁移后剩余项。

## P1：生命周期与调度边界

### M1 scheduler 生命周期边界（已完成 2026-12-30）

- manager 可先于 scheduler 构造，可晚于 scheduler 关闭后析构，也可与
  `scheduler::close()` 并发析构；独立的
  `test/manager_lifecycle_test.cpp` 覆盖并发关闭/析构，runtime 的
  `task_scope_test.cpp` 覆盖 scheduler close 与 task_scope 析构竞争。

### M2 批量 load 的分块与成本

- `spawn_load(span<const uri>)` 会把整个目标集合合并为一个 request；超大集合的
  计划/claims/提交成本可能阻塞调用线程。
- 需要 benchmark 和分块策略设计；不得恢复无句柄的公开 acquire。

### M3 commit 事务（后续并入多版本存储重写）

- graph merge 与 terminal publication 之间仍只有 basic guarantee。
- 不单独设计 staged rollback；后续数据/graph 存储重写时一起解决版本切换、
  提交/回滚和 generation 推进。

## P2：API 与可观测性

### M4 recipe 查询/编辑 API

- 目前只能 upsert，不能枚举/更新/删除 recipe；需要定义查询代际与 anchor
  兼容规则。
- 线程安全方向：查询返回带 revision 的不可变快照；编辑/删除进入 coordinator
  请求队列，用 `expected_revision` 和 commit unique lock 检测冲突。

### M5 load handle 诊断增强

- `loading_handle` 已删除；可在 `load_handle_type` 上增加阶段/每 URI 状态或错误
  聚合，不要让它变成 content handle 或 demand 来源。

### M6 文档与实现同步

- 公开 API、锁顺序、提交语义、load handle 行为变化时必须同步 README、
  AGENTS、overall-design 及模块文档。
- 已删除历史 API 不得通过 alias/compatibility wrapper 重新引入。

## 待定

- 是否为上层提供 table/snapshot 级 generation 观察入口（不使用旧
  `asset_generation()` 别名）；
- reload 与部分失败域的设计；
- prepared frame state 与 manager 的边界。
