# Manager 门面实现现状

> 模块：Manager 门面（`manager`、私有 `manager::state`、acquire/观察接口、recipe 提交）
>
> 设计见 [manager-design.md](manager-design.md)；剩余工作见 [manager-todo.md](manager-todo.md)。
>
> 状态：manager 已完整接入 producer registry、私有 state、coordinator；acquire/update 的 plan/执行/提交/取消/进度通过 manager 的 handle 可观察。recipe 查询/编辑 API、reaping、reload 未实现。

## 1. 文件与成员

| 文件 | 内容 |
| --- | --- |
| `src/cyberverse/resource/manager.hpp` | 公开接口、内联观察器、私有 `state`、成员声明 |
| `src/cyberverse/resource/manager.cpp` | 构造/析构、`asset_use_count`、acquire 两个重载、`submit_acquire`、`make_recipe_definition`、`spawn_upsert_recipe` |

成员（按声明顺序）：

```cpp
detail::producer_registry producers_;  // 先于 state_
state state_;                          // graph + slots + shared_mutex
std::unique_ptr<detail::load_coordinator> coordinator_; // 后于 state_
```

- `state` 是私有嵌套类型，`detail::load_coordinator` 是 friend；coordinator 构造只接收 `manager::state&`。
- `manager.hpp` 包含 `detail/asset_slot_set.hpp`、`detail/recipe_graph.hpp`、`detail/producer_registry.hpp`；`load_coordinator` 只前置声明，析构在 `manager.cpp` 中定义（此时类型完整）。
- `producer_map_type = unordered_map<string, unique_ptr<producer_base>>`；`load_handle_type = runtime::execution::handle<std::expected<void, std::error_code>>`。

## 2. 构造/析构

- `manager()` 委托给 `manager(producer_map_type{})`。
- `manager(producer_map_type)`：`producers_(std::move(producers))`，`coordinator_(make_unique<load_coordinator>(state_))`。
- `~manager() = default`（在 `.cpp` 中定义，确保 coordinator 完整类型可见）。
- registry 构造校验由 `producer_registry` 负责：空 id/空实现抛 `invalid_argument`。

## 3. 观察接口实现

头文件内联：

| 方法 | 实现 |
| --- | --- |
| `get(uri)` | `shared_lock`；`slots.data_of(slots.find(target))` |
| `get(range, out_generation)` | `shared_lock`；先读 `slots.generation()` 写 out；遍历 range `emplace(target, data_of(find(target)))`；sized range 先 `reserve` |
| `compute_updates(held)` | `shared_lock`；`updates_diff result`；`result.generation = slots.generation()`；遍历 held，`current != entry.second` 才 `emplace`；输入不复制 |
| `asset_contains` | `shared_lock`；`slots.contains` |
| `asset_generation` | 无锁；`slots.generation()` |
| `recipe_revision` | `shared_lock`；`graph.revision()` |
| `asset_count` | `shared_lock`；`slots.size()` |

`.cpp` 中：

- `asset_use_count(uri)`：`shared_lock`；`slots.use_count(target)`。

## 4. acquire 实现

辅助函数 `make_completed_load(result)`：

```cpp
auto [handle, state] = runtime::execution::create_handle_and_state<expected<void, error_code>>();
state->set_value(std::move(result));
return handle;
```

`acquire(uri)`：

1. 构造空 lease；`attach(slot_entry)` lambda：`lease.add(target, slot)`，`needs_load = data_of(slot) == nullptr`；
2. `shared_lock` 查找；命中则 `found = true` + attach；
3. 未命中：释放 shared，`unique_lock`，`attach(slots.find_or_create(target))`；
4. `!needs_load` → 返回 `{lease, make_completed_load({})}`；
5. 否则释放 state 锁，`submit_acquire({target})`，返回 `{lease, handle}`。

`acquire(span)`：

1. 空输入 → `{asset_lease{}, load_handle_type{}}`（unattached）；
2. `needs_load.reserve(targets.size())`；
3. `shared_lock`：按输入顺序遍历；`lease.contains(target)` 跳过；`slots.find` 为空则 break；否则 `lease.add`，data 为 null 则 push 到 needs_load；
4. 若 break：`unique_lock`，从同一 index 继续；已 lease 的跳过；`find_or_create` + `lease.add` + 记录缺失；
5. `needs_load.empty()` → completed success handle；否则把**全部缺失目标**作为**一个** acquire request 提交。

`submit_acquire(targets)`：

```cpp
detail::load_request request;
request.kind = detail::load_request_kind::acquire;
request.targets = std::move(targets);
return coordinator_->spawn_load(std::move(request));
```

注意：调用点已经不在 state 锁内；coordinator 的 `pump()` 会重新取 state lock 派生 acquire plan。

## 5. `make_recipe_definition` 实现

顺序与错误码：

| 步骤 | 失败返回 |
| --- | --- |
| `make_uri(description.uri)` | `target.error()`（URI/errc） |
| `description.producer.id.empty()` | `invalid_argument` |
| `producers_.find(id)` | 找不到 → `no_such_file_or_directory` |
| 依赖遍历：name 空 | `invalid_argument` |
| 依赖 `make_uri` | 依赖的 URI error |
| `dependency_uri == target` | `invalid_argument` |
| 依赖 URI 重复（`unordered_set`） | `invalid_argument` |
| `producers_.bind_params(producer, producer_description)` | 透传 producer 的 error；异常已在 registry 转 `invalid_argument` |
| 构造 `recipe_definition` | 异常（`invalid_argument`/`bad_alloc`）向调用方传播 |
| 组装 `input_declaration_type{name, uri.kind()}` | 无错误 |
| `producer->validate(version, params, declarations)` | false → `invalid_argument`；异常传播 |
| 成功 | 返回 definition |

细节：

- `producer_description` 先复制 `id`/`version`/`params.value_or(empty)`，再 `bind_params`，把结果写回 `producer_description.params`；因此 definition 中 params 一定是 decoded/empty。
- `definition_params = *definition.producer_desc().params`：`make_recipe_definition` 保证 params 已 engaged。
- 依赖声明顺序使用 definition 的**排序后**依赖列表（按 URI 文本），而不是输入 map 顺序。
- 没有 `catch`：definition 构造和 `validate` 异常由调用方 `spawn_upsert_recipe` 继续传播。

## 6. `spawn_upsert_recipe` 实现

1. 空 span → `make_completed_load({})`；
2. 构造 `load_request{kind=update}`；`definitions.reserve`；
3. 维护 `unordered_set<uri> targets`：
   - 逐个 `make_recipe_definition`；失败 → `make_completed_load(unexpected(error))`；
   - 重复 target → `make_completed_load(unexpected(invalid_argument))`；
   - 成功 → `definitions.push_back(make_shared<const recipe_definition>(move(*definition)))`；
4. 全部成功 → `coordinator_->spawn_load(move(request))`。

因此：manager 只做“单条 description 的转换 + 批量 target 去重”；缺失依赖、环、覆盖已有 recipe、dirty 传播由 `build_load_plan` 在 coordinator 中处理。

update commit 由 coordinator 在 manager state unique lock 内完成：merge plan subgraph 后调用 `graph.advance_revision()`，再发布值并推进 generation。`manager::recipe_revision()` 通过 shared lock 读取该 graph revision；acquire commit、失败和取消都不推进它。

## 7. 测试覆盖

`test/resource_model_test.cpp`（42 个用例中与 manager 直接相关的）：

- `manager acquire returns a demand lease and a failed-load handle`（空 registry → unknown producer 失败）；
- `manager acquire does not reload a published asset`；
- `manager acquire reports an unknown recipe`；
- `manager acquire defers behind an in-flight recipe update`；
- `manager acquire cancellation is reported through the handle`；
- `manager get returns asset data maps and optional generation`；
- `manager compute_updates compares held asset data pointers`；
- `compute_updates ignores recipe revision when the asset pointer is unchanged`（revision 前进但 asset 指针不变时无 diff）；
- `manager spawn_upsert_recipe reports prebuild errors through handles`；
- `manager binds source producer params at definition conversion`；
- `manager reports producer param decode errors through handles`；
- `manager spawn_upsert_recipe delegates graph validation to coordinator`；
- `asset_set tracks acquired URIs, updates and pins copies`；
- `producer execution failures do not commit graph or publish data`（含 `recipe_revision` 检查）；
- `manager load reports wave progress through the handle`；
- `manager load cancellation leaves the graph and generation unchanged`（revision 也不变）；
- `manager destruction cancels and joins an in-flight load`；
- `manager defers a dependent request behind an active provider`；
- `manager fails a deferred dependent after its provider is cancelled`；
- `manager defers a conflicting same-target request and retries it`；
- `manager admits an independent request while another job is active`；
- `manager discards successful earlier waves when a later wave fails`；
- `manager destruction cancels active jobs and pending dependents`；
- `manager skips dispatching a cancelled deferred request`；
- `asset_slot_set publishes values and advances generation`（直接覆盖 slot_set 发布/generation；manager commit 路径由 load 用例覆盖）；
- `recipe_graph assigns graph-local revisions on merge`（图级 revision 语义）。

`test/resource_flow_test.cpp`（5）：JSON 配置 upsert 后 acquire 复用、acquire-first、in-flight update 下 deferred acquire、asset_set 跟踪/pin、params 解码失败在入队前报错；update commit 后断言 `recipe_revision`/generation 推进，持有当前 asset 指针时 `compute_updates` 不产生 diff，no-op acquire 不改变 revision。

编译期断言覆盖：

- manager acquire 返回 tuple、range get 返回 map、`compute_updates` 接受调用方 map/pair 序列、`updates_diff` 形状；
- 旧 `multi_get_result`/async load/manager 旧名不存在；
- `asset_set` 的 acquire/update/get/pin 形状；
- manager/asset_slot_set API 形状。

## 8. 已知限制

- 没有 recipe 查询/编辑 API；graph 不对外暴露。
- 没有 reaping；零需求 slot 保留。
- `reload` 由 coordinator 返回 `operation_not_supported`。
- `acquire` 在调用线程上派生 acquire plan；大图/大批量可能阻塞调用线程（尚无 profile）。
- 批量 acquire 为每个唯一 URI 分配 lease 节点；超大 N 可能需要分块 API（不要加 async acquire）。
- `spawn_upsert_recipe` 的 definition 转换在调用线程同步执行；producer `validate` 可能较重。
- registry 在 manager 构造时一次性注入且 `find` 线性；producer 只能在启动时全部加载，不支持热注册/替换（设计要求，不是 TODO）。
- `asset_generation()` 与随后 `get()` 不保证同一版本；需要强一致时用 range get 的 out 参数。
- `recipe_revision()` 是 graph-local 的 commit 计数，不是内容身份；跨 manager 比较无意义。
- manager 析构会阻塞等待 in-flight job；不能在 pool worker 上析构。
- 无公开指标（queue depth/active jobs/acquire 成本）。
