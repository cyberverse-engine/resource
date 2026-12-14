# Manager 门面设计

> 模块：Manager 门面（`manager`、私有 `manager::state`、acquire/观察接口、recipe 提交）
>
> 实现现状见 [manager-module.md](manager-module.md)；剩余工作见 [manager-todo.md](manager-todo.md)；总体设计见 [overall-design.md](overall-design.md)。

## 1. 角色

`manager` 是 resource 的唯一组装点与公开门面：

- 拥有**已提交的 recipe graph**与**已发布的 asset slot 表**，两者共用一把 state mutex；
- 拥有不可变 `detail::producer_registry`，为 recipe definition 提供非拥有 producer 指针和参数解码；
- 拥有 `detail::load_coordinator`，把 `spawn_upsert_recipe` / `acquire` 的请求转成计划、执行与提交；
- 向调用方暴露资产观察、需求登记和 recipe 提交接口，不暴露 graph/plan/coordinator。

manager 不实现具体算法：资产存储委托 `asset_slot_set`/`asset_lease`，recipe 转换委托 `recipe_definition`，加载/提交委托 coordinator。它的价值是**所有权、锁编排和公开契约**。

## 2. 成员布局

```cpp
class manager {
  detail::producer_registry producers_; // 先于 state_ 声明
  struct state {
    detail::recipe_graph graph;
    detail::asset_slot_set slots;
    mutable std::shared_mutex mutex;
  } state_;
  std::unique_ptr<detail::load_coordinator> coordinator_; // 后于 state_ 声明
};
```

声明顺序是生命周期契约：

1. `producers_` 先于 `state_` 构造、后于 `state_` 析构：graph 中的 definition 持有非拥有 `producer_base*`，必须保证 registry 比它们活得久。
2. `coordinator_` 后于 `state_` 构造、先于 `state_` 析构：coordinator 引用 `state_`，且在析构时 join 所有 job；不能反过来。
3. `coordinator_` 用 `unique_ptr` + 前置声明打破头文件循环：`manager.hpp` 不需要包含 `load_coordinator.hpp`。

`manager.hpp` 因按值持有 registry/state 而包含 `detail/asset_slot_set.hpp`、`detail/recipe_graph.hpp`、`detail/producer_registry.hpp`。这是公开头包含 detail 的**显式例外**；消费者不得命名这些 detail 类型。

## 3. 公开接口契约

### 3.1 构造/析构

- `manager()`：空 producer registry；资产操作可用，引用 producer 的 upsert 会失败（unknown producer）。
- `explicit manager(producer_map_type)`：move 进 registry；空 id/空实现抛 `std::invalid_argument`；分配失败抛 `std::bad_alloc`。
- 不可复制/移动；析构会关闭并 join coordinator 的 in-flight job（阻塞），不得在 pool worker 上析构。

### 3.2 观察

| 接口 | 锁 | 语义 |
| --- | --- | --- |
| `get(uri)` | state shared | 当前已发布值；缺失/未加载返回 null；不登记需求 |
| `get(range, out_generation)` | state shared | 每个唯一 URI 一个值；同一锁内写 generation；缺失/未加载 null；不登记需求 |
| `compute_updates(held)` | state shared | 按 `shared_ptr` 指针身份比较；只返回变化项；null 表示当前未加载；输入只遍历一次、不复制 |
| `asset_contains(uri)` | state shared | slot 是否存在（有需求即存在，不代表已加载） |
| `asset_generation()` | 无锁 | slot set 的 atomic generation |
| `recipe_revision()` | state shared | 已提交 recipe graph 的 graph-local revision；update commit 后 +1，acquire 不变 |
| `asset_count()` | state shared | slot 数（含未加载） |
| `asset_use_count(uri)` | state shared | 当前 lease 需求计数；不存在为 0；不登记需求、不创建 slot |

`updates_diff{generation, updated}`：`updated` 只含“held 指针 ≠ current 指针”的 URI；`null` 与 `null` 视为相等；changed 到 null 表示当前卸载。`generation` 是 asset 发布表 epoch，不是 recipe revision；`compute_updates` 不读取也不返回 graph revision，需要 graph epoch 时调用 `recipe_revision()`。

### 3.3 acquire

`acquire(uri) -> tuple<asset_lease, load_handle_type>`：

1. shared lock 查 slot；命中则 `lease.add`，并根据 data 是否为 null 决定是否需要加载；
2. miss → 释放 shared，取 unique，`find_or_create`，`lease.add`；
3. 若不需要加载：返回 `{lease, 已完成成功的 handle}`；
4. 需要加载：释放 state lock，构造 `load_request{acquire, {target}}`，提交 coordinator，返回其 handle。

`acquire(span) -> tuple<asset_lease, load_handle_type>`：

- 空输入 → `{空 lease, 未 attach 的 handle}`；
- shared lock 遍历：已 lease 的 URI 跳过；全部命中则继续；第一个 miss 释放 shared，取 unique 继续创建剩余 slot；
- 每个唯一 URI 一条 lease 引用；所有缺数据目标合并为**一个** acquire request（单一失败域）；
- 无缺失 → 已完成成功 handle。

设计约束：

- 需求登记必须**同步**；不提供 async acquire/start acquire。
- state lock 必须在提交前释放：coordinator 的 `pump()` 会在调用线程上重新取 state lock 派生 plan。
- acquire 只保证目标有已发布值，不沿反向边扩展；不强制 reload 已发布值。
- 错误/取消通过 handle 的 `expected<void, error_code>` 返回；unknown target 为 `no_such_file_or_directory`，scheduler 未初始化为其错误码。

### 3.4 recipe 提交

`spawn_upsert_recipe(std::span<const desc::recipe>)`：

- 空 batch → 已完成成功 handle；
- 逐个 `make_recipe_definition`：
  - `make_uri(uri)`；失败返回该 error；
  - producer id 空 → `invalid_argument`；registry 找不到 → `no_such_file_or_directory`；
  - 依赖名空、依赖 URI 无效、依赖 URI 重复、自依赖 → 返回错误；
  - `bind_params` 解码 source params；producer 的错误码透传，抛异常 → `invalid_argument`；
  - 构造 definition（kind/依赖规范化/producer 非空/params 非 source）；异常向调用方传播；
  - `producer.validate(version, params, declarations)`；false → `invalid_argument`；异常传播；
- 批量重复 target URI → `invalid_argument`；
- 全部成功后构造 `load_request{update, definitions}`，提交 coordinator；返回其 handle。

**不**在 manager 做图校验：依赖是否存在、是否成环、是否覆盖已有 recipe、dirty 传播都由 coordinator/pump + plan builder 完成。这样 manager 的转换保持“单条 definition 合法性”，图规则集中在一处。

## 4. 锁与线程安全

| 路径 | 锁 |
| --- | --- |
| `get`/range get/`compute_updates`/`asset_contains`/`asset_count`/`asset_use_count` | state shared |
| `acquire` 命中 | state shared |
| `acquire` miss / 创建 slot | state unique |
| coordinator commit / 未来 reaping | state unique |
| `asset_generation` | 无锁 atomic |
| `recipe_revision` | state shared |
| `spawn_upsert_recipe` 的 definition 转换 | 无 state 锁（只读 registry） |
| `spawn_upsert_recipe` 提交 | coordinator 自己的锁；pump 内取 state shared |

线程安全承诺：

- 查询/acquire 可并发调用；graph 与 slots 同锁，故读者看到一致的“配置 + 数据”版本。
- `asset_set`/`asset_lease` 本身不内部同步；调用方需串行化。
- handle/completion state 内部同步；producer 必须 const/线程安全。
- manager 不得与 `scheduler::close()` 并发析构；可在 scheduler 对象之后析构（coordinator scope 会被 scheduler close 管到）。

## 5. 生命周期

- manager 必须比所有 `asset_set`、所有 acquire 调用活得久。
- lease 通过 `shared_ptr<asset_slot>` 可以在 manager 销毁后继续存活并安全析构；但不能再通过 manager 查询。
- `get`/`pin` 返回的 `shared_ptr` 让旧值继续存活。
- coordinator 析构 join 所有 job，确保 job 回调不再访问 `state_`；pending 请求全部完成 `operation_canceled`。
- registry 在 manager 构造时一次性注入且不可变；按设计 producer 只能在启动时全部加载，明确不支持运行时注册/替换。definition/plan 的非拥有 producer 指针在 manager 生命周期内有效。

## 6. 不变量

1. `state::mutex` 同时保护 graph 与 slots；不存在只持其中一个的公开路径。
2. 每个 `acquire` 返回的 lease 恰好为唯一输入 URI 各持一条需求；duplicate URI 折叠。
3. 已发布目标 acquire 不产生 producer 执行；空 batch 返回 unattached handle。
4. `spawn_upsert_recipe` 只做单条 definition 校验与批量重复 target 检查；图校验在 coordinator。
5. 观察接口不登记需求、不创建 slot（`asset_contains`/`asset_use_count`/`get`）。
6. `asset_generation` 单调不减；非空 commit 推进一次。`recipe_revision` 只在 update merge 成功后推进一次；acquire、失败、取消都不改变它；跨 manager 比较无意义。
7. manager 析构后不再有 job 回调；handle 可以在 manager 之后安全销毁（completion state 由 shared_ptr 持有）。

## 7. 明确不在本模块

- 资产值/lease/slot 语义：见 [asset-design.md](asset-design.md)。
- recipe 描述/图：见 [recipe-design.md](recipe-design.md)。
- 计划/执行/提交算法：见 [load-design.md](load-design.md)。
- recipe 查询/编辑 API、reaping：见 [manager-todo.md](manager-todo.md)；producer registry 的一次性加载约束见 [load-design.md](load-design.md) 的 producer 契约。
