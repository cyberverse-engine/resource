# 加载与执行实现现状

> 模块：加载与执行（`producer_base`/`producer_registry`、`load_request`、`load_claims`、`load_plan`、`load_plan_build`、`load_job`、`load_executor`、`load_coordinator`）
>
> 设计见 [load-design.md](load-design.md)；剩余工作见 [load-todo.md](load-todo.md)。
>
> 状态：update/acquire 的队列、计划派生、claims 准入、deferral、波前执行、成功门控提交、发布/generation、取消、进度均已实现并接入 manager。reload、多失败域、cache、dataflow 锁、事务回滚未实现。

## 1. 文件与职责

| 文件 | 内容 |
| --- | --- |
| `src/cyberverse/resource/producer_base.hpp` | 公开 producer 接口（`validate`/`execute`/`load_params`） |
| `src/cyberverse/resource/detail/producer_registry.hpp/.cpp` | 不可变 id→producer 表、`find`/`validate`/`load_params`/`bind_params` |
| `src/cyberverse/resource/detail/load_request.hpp` | `load_request_kind`、`load_request` |
| `src/cyberverse/resource/detail/load_claims.hpp/.cpp` | `load_claims`、`conflicts_with`、`derive_load_claims` |
| `src/cyberverse/resource/detail/load_plan.hpp/.cpp` | 不可变 plan、构造校验、访问器 |
| `src/cyberverse/resource/detail/load_plan_build.hpp/.cpp` | `build_load_plan`、`build_acquire_plan`、`load_plan_error`/`reason` |
| `src/cyberverse/resource/detail/load_job.hpp` | `load_job_state`、`load_result`、`load_job` |
| `src/cyberverse/resource/detail/load_executor.hpp/.cpp` | `execution_layout`、`build_execution_layout`、`async_evaluate_plan` |
| `src/cyberverse/resource/detail/load_coordinator.hpp/.cpp` | `spawn_load`、`pump`、`on_job_finished`、`commit_plan`、scope/析构 |

全部编进核心 target；依赖 runtime 的 `execution::handle`、`scheduler`、`task_scope`、`async_when_all` 与 stdexec。`producer_base` 公开命名 `stdexec::task`；resource 不使用 `scope_handle`。

## 2. 请求、claims、plan

`load_request`：

- `kind` 默认 `update`；`definitions`（update）、`targets`（acquire/reload）、`submission_sequence`（coordinator 写入）。
- `reload` 在 `pump()` 的 switch 中直接生成 `operation_not_supported` 的 `load_plan_error`，不进入 builder。
- 结构体有 `// TODO(load-reload)`，提示实现或删除该 kind/payload。

`load_claims`：

- `conflicts_with`：先遍历本 claims 的 `writes`，与对方 `reads`/`writes` 相交即冲突；再遍历本 `reads`，与对方 `writes` 相交即冲突。
- `derive_load_claims`：`writes` = plan 子图的所有 node URI；`reads` = materialized input 的所有 key；其它字段不参与。

`load_plan` 构造校验（`detail/load_plan.cpp`）：

1. `sub_graph_` 非空；
2. dirty ⊆ load；
3. load ⊆ subgraph；
4. `load_order.size() == load_nodes.size()`，无重复，且都在 load 集；
5. materialized input 非空、在子图内、不是 load node；
6. 每个子图节点有 definition；definition URI/kind 匹配、producer 非空、producer id 非空；definition 的依赖集合与节点邻接一一匹配（name → node URI），邻接中的依赖必须属于子图；
7. 对每个 load node 按 order 检查：load 依赖必须更早；非 load 依赖必须有非空 materialized input。

违规抛 `std::invalid_argument`。

## 3. 计划派生实现

`load_plan_error_reason` → `std::error_code` 映射：

| reason | code |
| --- | --- |
| `unsupported_request` | `operation_not_supported` |
| `duplicate_target` | `file_exists` |
| `missing_dependency` / `unknown_target` | `no_such_file_or_directory` |
| `missing_definition` / `cycle` / `invalid_plan` | `invalid_argument` |

`make_empty_plan()`：空 graph + 空集合/order；构造异常转 `invalid_plan`。

`finalize_plan`（update/acquire 共用）：

1. `published_cache` 把每个 published lookup 缓存一次，保证计划组装期间值不变，并 pin `shared_ptr`；
2. `can_materialize(target)` 递归：dirty 节点不可 materialize；无 definition 或无 published data → false；否则所有依赖都可 materialize 才为 true；结果 memoize；
3. 从 dirty 做 DFS 依赖闭包：先 `closure.insert`；无 definition → `missing_definition`；可 materialize → 放进 `materialized_inputs`，否则放进 `load_nodes`；继续访问依赖；依赖不在 lookup → `missing_dependency`；
4. 用 closure 构建候选子图：先加所有节点，再加边；边被拒绝 → `invalid_plan`；
5. 只对 load_nodes 做 Kahn 拓扑排序（依赖是 load node 才计入 indegree/邻接）；order 大小不等于 load 集 → `invalid_plan`；
6. `make_shared<const load_plan>`；`invalid_argument` → `invalid_plan`。

`build_load_plan`：

- `kind != update` → `unsupported_request`；
- 空 definitions → 空 plan；
- 把 committed graph 全量复制到 `candidate_map`（definition + 依赖名→URI；topology-only 也复制）；
- 用 request definitions 覆盖；重复 target → `duplicate_target`；
- 缺依赖 → `missing_dependency`；
- 对完整候选图做 Kahn 环检查（对全部节点，不只请求子集）；失败 → `cycle`；
- dirty = changed + 沿 `dependents` 的传递闭包；
- finalize。

`build_acquire_plan`：

- 空 targets → 空 plan；
- 去重；有 published data → 跳过；
- 图中无节点或无 definition → `unknown_target`；
- dirty 只含缺失目标，不扩展 dependents；
- finalize。

## 4. coordinator 实现

`spawn_load(request)`：

1. `create_handle_and_state<expected<void, error_code>>()`；
2. 持 `mutex_`：`closing_` 则标记 rejected；否则 `request.submission_sequence = next_sequence_++`（从 1 开始），`pending_.push_back({request, completion})`；
3. rejected → 完成 `operation_canceled`；否则 `pump()`；返回 handle。

`pump()`：

- 持 coordinator mutex；`closing_` 时把 pending 全部移到 rejected（完成后为 `operation_canceled`）。
- 否则循环直到一轮没有进展：
  1. 收集 `provider_targets`：所有 active job 和 pending request 的 definition URI（只来自 update 请求的 `definitions`）；
  2. 逐条弹出 pending，持 manager state shared lock 派生 plan：
     - update → `build_load_plan`；
     - acquire → `build_acquire_plan`；
     - reload → `operation_not_supported`。
  3. plan 失败：
     - `missing_dependency` 且 `provider_targets` 含该 dependency，或 `unknown_target` 且含该 target → 放回 deferred（等 provider）；
     - 否则完成 handle 的 unexpected，`progress = true`，继续。
  4. plan 成功但 completion 已 `stop_requested()` → 完成 `operation_canceled`，不 dispatch，`progress = true`。
  5. 派生 claims，与任一 active job 冲突 → deferred。
  6. 否则 `active_.emplace(sequence, load_job{request, plan, claims, result={}, completion})`，持锁调用 `spawn_job_locked(sequence)`；spawn 错误记入 `failed_jobs`，稍后走 `on_job_finished` 正常完成。
  7. 本轮结束把 `pending_ = deferred`。
- 释放锁后：完成 rejected（canceled）；对 `failed_jobs` 调 `on_job_finished(sequence, load_result{error})`（这样 active 条目被 erase、handle 完成一次）。

`spawn_job_locked`（要求持 `mutex_`）：

- 取 active job；取 `default_scheduler()`；
- `scope_` 不存在时 `scheduler.make_scope()`：返回 `std::optional<task_scope>`；为空 → `not_initialized`；scope 构造抛出的 `std::system_error` → 返回其 `error_code`；
- `pool = scope_->scheduler()`；为空 → `closed`；
- context：`stop = completion->stop_token()`；`on_progress` 调 `completion->set_progress(value)`；
- `async_evaluate_plan(job.plan, *pool, context)` 后接 `then(on_job_finished)`、`upon_error(io_error)`、`upon_stopped(operation_canceled)`；
- `scope_->submit(terminal)` 返回提交错误。

`on_job_finished(sequence, result) noexcept`：

1. 持 coordinator mutex；找不到 active 直接返回；断言 job.state == running；
2. 保存 completion，`job.result = move(result)`；
3. 有 error：`operation_canceled` → cancelled，否则 failed；outcome = unexpected(error)；
4. 无 error：state=committing；取 manager state unique lock；`commit_plan(job)`；`bad_alloc` → `not_enough_memory`，其它异常 → `io_error`；解锁；失败 → failed + outcome，成功 → completed；
5. `active_.erase`；
6. 释放锁后 `complete(completion, outcome)`、`pump()`，都 catch 所有异常；
7. 若 bookkeeping 自身抛异常：若已有 completion，尝试完成 `io_error`，然后返回。

`commit_plan(job)`：

- plan null → `invalid_argument`；
- `result.values` 非空时：每个值非空、key 是 load node、数量等于 load_nodes 数量；否则 `invalid_argument`；
- `result.values` 为空但 load_nodes 非空 → `invalid_argument`；
- update：`merge_sub_graph(plan.sub_graph())` 失败 → `invalid_argument`；成功后立即 `state_.graph.advance_revision()`；
- acquire：不 merge，不改变 graph revision；
- 空 values → 成功返回（不 publish、不推进 generation；update 的 revision 已在 merge 后推进）；
- 逐项 `publish`；`bad_alloc` → `not_enough_memory`；
- `advance_generation()`；成功。
- `// TODO(transaction)`：merge 先于 publish，merge/publish 中途失败无法回滚；revision 在 merge 后已推进，generation 不推进，graph/slots 可能部分变更。

`active_count()`/`has_pending()`：持 coordinator mutex 返回大小；不是公开 API。

析构：

1. 持 mutex：`closing_ = true`；对每个 active job `completion->request_stop()`；`scope_->close()`；
2. 释放锁后 `scope_->join()`（catch 所有异常；析构不抛）；
3. 取 mutex 移出 `pending_`；对每个 pending 完成 `operation_canceled`（catch 异常）。

## 5. executor 实现

`execution_layout`：`index`（URI→load_order 下标）、`waves`（按 depth 分组）。

`build_execution_layout`：

- 按 load_order 填 index；
- 按 order 遍历：节点缺失/无 definition → `invalid_argument`；depth = 0；对每个依赖：若已产生，depth=max(depth, 依赖depth+1)；否则若不在 materialized_inputs → `invalid_argument`；写入 depth/waves。

`async_evaluate_plan`：

| 情况 | 结果 |
| --- | --- |
| `plan == nullptr` | `error = invalid_argument` |
| 入口 stop 已请求 | `operation_canceled` |
| layout 分配失败 | `not_enough_memory` |
| layout 校验失败 | `invalid_argument` |
| 空 load 集 | 成功空 values；调用 `on_progress(1.0f)` |
| 波前 stop | `operation_canceled` |
| 同波 producer 失败 | 清空 values，返回该 `std::system_error::code()` |
| 同波分配失败 | `not_enough_memory` |
| 其它异常 | `io_error` |
| 最后一波后已 stop | `operation_canceled` |
| 结果槽有 null | 清空 values，`io_error` |
| 成功 | values 按 load_order 顺序填满 |

节点执行（`async_evaluate_node`）：

- 查 `plan.sub_graph().find(target)`；缺失/无 definition → `no_such_file_or_directory`；
- producer 为空 → `invalid_argument`；
- 按 definition 依赖顺序组装 inputs：本 plan 已产生的依赖取结果槽，否则取 materialized input；取不到 → `no_such_file_or_directory`；
- params = `producer_desc().params.value_or(producer_params{})`；
- `co_await producer->execute(version, params, span{inputs})`；
- 返回 null → `io_error`；`kind() != target.kind()` → `invalid_argument`；
- 写入 `values[index.at(target)]`。

错误通过 `std::system_error` 抛出，`async_when_all` 以 exception_ptr 传播，驱动协程捕获并转为 `load_result::error`。

## 6. producer registry 实现

- 构造：move map；遍历校验 id 非空、`unique_ptr` 非空；违规抛 `invalid_argument`。
- `find`：`std::find_if` 线性扫描 `unordered_map`，按 `string_view` 精确比较；未找到返回 null。
- `contains`：`find != nullptr`。
- `validate(descriptor)`：只检查 `contains(descriptor.id)`。
- `decode(producer, version, params)`：调 `producer.load_params`；`!decoded` 透传 error；成功把 `shared_ptr<const void>` 包装成 `producer_params`；`std::exception`/其它异常 → `invalid_argument`。
- `bind_params(producer, declaration)`：`declaration.params.value_or({})`；非 source 原样返回；source → `decode`。
- `load_params(id, version, params)`：先 `find`；未知 id → `invalid_argument`；非 source 原样返回；source → `decode`。
- 无注册/替换 API；registry 不可变。

## 7. 测试覆盖

`test/load_executor_test.cpp`（23 个用例）：

- `build_execution_layout`：链、独立兄弟、materialized 依赖、空 plan；
- `async_evaluate_plan`：按序产出、独立节点真实并发、首错停同波/跳过后续波、入口取消、null plan、producer 返回 null、波运行中取消、按输入名传依赖值、pinned materialized input、单调波进度、后续波失败丢弃已成功波、波间取消、输出 kind 校验；
- `build_acquire_plan`：缺失目标闭包、已发布依赖 materialization、依赖子树缺数据时重载、已发布目标跳过且不扩展 dependents、未知目标、重复目标。

`test/resource_model_test.cpp` 中与 load 相关的用例：

- `load_claims detects read/write conflicts`；
- `manager spawn_upsert_recipe reports prebuild errors through handles`；
- `manager spawn_upsert_recipe delegates graph validation to coordinator`；
- `manager binds source producer params at definition conversion` / `manager reports producer param decode errors through handles`；
- `manager acquire ...`（failed-load handle、no-op published、unknown recipe、deferred behind update、cancellation）；
- `producer execution failures do not commit graph or publish data`；
- `manager load reports wave progress through the handle`；
- `manager load cancellation leaves the graph and generation unchanged`；
- `manager destruction cancels and joins an in-flight load`；
- `manager defers a dependent request behind an active provider` / `manager fails a deferred dependent after its provider is cancelled`；
- `manager defers a conflicting same-target request and retries it` / `manager admits an independent request while another job is active`；
- `manager discards successful earlier waves when a later wave fails`；
- `manager destruction cancels active jobs and pending dependents` / `manager skips dispatching a cancelled deferred request`；
- `load_plan builder derives claims and reports missing dependencies`；
- `producer_registry resolves producers and binds params`（查找/绑定/解码/错误码/异常兜底）；
- 编译期断言覆盖 load_request/claims/job/coordinator/plan/producer API 形状与 `reload` 的 `decltype`。

`test/resource_flow_test.cpp`（5 个用例）从公开面覆盖：JSON 配置 upsert 后 acquire 复用、acquire-first、in-flight update 下 deferred acquire、asset_set 跟踪/pin、params 解码在入队前失败。

## 8. 已知限制

- `reload` 只有枚举/拒绝路径；`load_request` 有 TODO 提示实现或删除。
- 整 plan 单失败域；无多 closure、无独立 terminal 失败隔离。
- commit 不是原子事务；merge/publish 中途失败无法回滚（`TODO(transaction)`）。
- 无中间值 cache、dataflow 锁、重试/backoff、speculative 执行。
- 进度是公开的 handle 标量（`handle::progress()`，0..1）与 `status()`；没有 phase/每波详情或订阅 API。executor 的 per-wave 回调由 coordinator 转发到 completion state 的 `set_progress`。
- 无队列深度/active job/失败分类等公开指标；`active_count`/`has_pending` 是内部接口。
- 执行器只有波前实现（`build_execution_layout` + `async_evaluate_plan`）；执行器抽象与 sequential/dag 策略见 [load-todo.md](load-todo.md) L28。
- 并发上限由 `default_scheduler()` 的 pool 决定；executor 不限制每波并发度。
- 依赖深度布局是静态的；不支持执行中动态扩展图、增量拓扑或 graph-as-sender。
- revision 只标记 graph 写入；`build_load_plan` 的 dirty 集合仍来自 request definitions + 反向 dependents，不读取 node revision。update merge 会重戳整个 plan 子图，包括值未变化的 closure 节点。
- `pump()` 在调用线程/完成回调线程上派生 plan；大图/大批量可能阻塞该线程。
- 被取消的 deferred request 不会主动唤醒 `pump()`，要等下一次提交或 job 完成。
- producer registry 在 manager 构造时一次性注入且不可变；设计要求 producer 只能在启动时全部加载，不支持热注册/替换。`find` 是线性扫描（性能备注，不是 TODO）。
