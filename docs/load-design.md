# 加载与执行设计

> 模块：加载与执行（`producer_base`/`producer_registry`、`load_request`、`load_claims`、`load_plan`、`load_plan_build`、`load_job`、`load_executor`、`load_coordinator`）
>
> 实现现状见 [load-module.md](load-module.md)；剩余工作见 [load-todo.md](load-todo.md)；总体设计见 [overall-design.md](overall-design.md)。

## 1. 目标与范围

本模块把“已经校验过的 recipe 定义”变成“manager 中已发布的值”：

```
load_request（intent）
  │ pump：取 manager state shared lock
  ├─ build_load_plan / build_acquire_plan（候选图/闭包/order）
  ├─ derive_load_claims + 与 active job 冲突检查
  ▼
load_job（active；持有 plan/claims/completion）
  │ task_scope::submit → pool
  ▼
load_executor（按依赖深度分波、波内并发）
  │ 成功：每个 load node 一个 asset_data
  ▼
on_job_finished（noexcept；state unique lock）
  └─ commit_plan：update 合并子图 / acquire 只发布值；publish + generation++
```

本模块负责：

- producer 公开接口与不可变 registry；
- 请求排队、候选计划派生、claims 准入、延迟（deferral）；
- 波前 producer 执行、失败域、取消、进度；
- 成功门控提交、发布与 generation 推进；
- job 生命周期与 `task_scope` 所有权。

明确不做：

- 不实现线程池/调度器（使用 `runtime::execution::default_scheduler()`）；
- 不做多 closure/独立失败域（当前整 plan 单一 all-or-none）；
- 不做中间值 cache、dataflow 锁、重试/回退（后续设计）；
- 不做 recipe 语义校验（属于 [recipe-design.md](recipe-design.md)）和 manager 门面（属于 [manager-design.md](manager-design.md)）。

## 2. producer 契约

`producer_base` 是公开的 URI-agnostic producer 接口：

```cpp
class producer_base {
  using params_type = desc::producer_params;
  using input_declaration_type = std::tuple<std::string, resource::kind>;
  using input_data_type = std::tuple<std::string, std::shared_ptr<asset_data>>;
  using task_type = stdexec::task<std::shared_ptr<asset_data>>;

  virtual bool validate(uint32_t version, const params_type&, span<input_declaration_type>) const = 0;
  virtual task_type execute(uint32_t version, const params_type&, span<input_data_type>) const = 0;
  virtual expected<shared_ptr<const void>, error_code>
  load_params(uint32_t version, const params_type&) const = 0;
};
```

设计约束：

- producer 不接收 URI，也不接收 scheduler；它只看命名输入和参数。
- `validate` 在 manager 的 definition 转换阶段同步检查 version/params/输入声明；coordinator 的 admission 不再调用它。`execute` 返回 sender，不得阻塞调用线程；取消从 task environment 的 stop token 继承。
- `load_params` 只在 params 为 source 时由 registry 调用；成功 null 表示无参数；预期失败返回 `unexpected(error_code)`；抛异常被视为实现缺陷，registry 转成 `invalid_argument`。
- producer 在构造后必须 const/线程安全：同一 producer 可能被多个 job/波次并发调用。
- 输入 span 是借用的：producer 若在 suspension 后还需要输入，必须自己复制 tuple；executor 保证 span 在 task 完成前有效。

`producer_registry`：

- 构造时 move 进 `id → unique_ptr<producer_base>`，校验 id 非空、实现非空；之后不可变。
- **一次性加载约束**：producer 只能在启动时一次性全部注入；registry 不提供注册、替换、删除 API，运行时不接受新 producer。热注册/替换不是待实现功能，而是明确不支持的设计选择。
- `find` 返回非 const `producer_base*`（import/definition 需要存非拥有指针）；unknown 返回 null。
- `validate(descriptor)` 只检查 id 是否存在；version/params/输入由 producer 自己的 `validate` 检查。
- `bind_params(producer, declaration)`：empty/decoded 原样返回；source 调 `producer.load_params(version, params)`，透传错误码，异常转 `invalid_argument`。
- 设计上按 id 查找即可；version 不是 key 的一部分，由 producer 自己支持多版本。

## 3. 请求与计划

### 3.1 `load_request`

队列中只保存**意图**，不保存 plan/claims/graph/pinned data：

| 字段 | 语义 |
| --- | --- |
| `kind` | `update` / `reload` / `acquire` |
| `definitions` | update 的新/变更定义（`shared_ptr<const recipe_definition>`） |
| `targets` | acquire/reload 的根 URI |
| `submission_sequence` | coordinator 分配的 FIFO/调试用序号 |

这样请求可以跨越 commit 等待而不 stale：下次 pump 用最新 graph 和 published data 重新派生。`reload` 目前统一返回 `operation_not_supported`。

### 3.2 `load_plan`

不可变、move-only 的一次执行快照：

- `sub_graph()`：完整依赖闭合快照，**每个节点必须有 definition**（update commit 直接 apply 整个子图；执行也需要 definition）。
- `dirty_nodes()`：本次操作要求重新求值的根（update：变更节点 + 传递 dependents；acquire：缺失目标，不扩展 dependents）。
- `load_nodes()`：本 plan 需要产出的节点；是 dirty 的超集。
- `materialized_inputs()`：不由本 plan 产出、但已发布且整棵依赖子树都可用的输入值，pinned 为 `shared_ptr<asset_data>`。
- `load_order()`：恰好是 load 集合的 dependency-first 顺序。

构造校验：

- dirty ⊆ load ⊆ sub graph；
- `load_order` 覆盖每个 load node 恰好一次；
- 每个子图节点有 definition，且 URI/kind/producer/命名依赖与节点邻接一致；
- 每个 load node 的依赖要么是更早的 load node，要么有非空 materialized input；
- materialized input key 必须是非 load 的子图节点。

语义：整个 plan 是**单一 all-or-none 失败域**；任一节点失败则整次加载失败，不发布任何值。多 closure/独立失败域是后续设计。

### 3.3 计划派生

更新计划（`build_load_plan`）：

1. 把已提交 graph 复制成局部 `candidate_map`（definition + 依赖名→URI；topology-only 节点也复制）；
2. 用 request definitions 覆盖同 URI 节点，记录 `changed_targets`；重复 target → `duplicate_target`（`file_exists`）；
3. 校验每个依赖存在于候选图，否则 `missing_dependency`（`no_such_file_or_directory`）；
4. 对完整候选图做 Kahn 环检查，失败 `cycle`（`invalid_argument`）；
5. dirty = changed + 沿反向边的全部传递 dependents；
6. 交给共享 finalize：从 dirty 出发遍历完整依赖闭包；不能 materialize 的节点进 load 集；能 materialize 的节点 pin 为输入并继续遍历；完成子图、order、最终 `load_plan` 校验。

“可 materialize”是保守递归判定：节点不在 dirty、有已发布数据、且它的**整棵依赖子树**都可 materialize。这避免 acquire/update 消费一个建立在不可用依赖上的旧值。

获取计划（`build_acquire_plan`）：

1. 去重 targets；已有 published data 的目标跳过（acquire 是 ensure-loaded，不是强制 reload）；
2. 图中不存在或无 definition 的目标 → `unknown_target`（`no_such_file_or_directory`）；
3. dirty 只含缺失目标，**不沿反向边扩展**；
4. 交给同一 finalize（前向闭包、materialization、order、校验）。

空请求返回空 plan（空子图、空 load 集、空 order）。

## 4. claims 与准入

`load_claims`：

- `writes` 保守包含整个 plan 子图的 URI，因为 update commit 会直接 apply 该子图；即使只有部分节点重新求值，结构也可能变化。
- `reads` 包含所有 materialized input URI（执行会读这些 pinned 值）。
- 冲突规则：`writes ∩ (other.reads ∪ other.writes)` 或 `reads ∩ other.writes` 即冲突。

准入（`pump`）：

- 持 coordinator mutex，取 manager state shared lock 派生 plan；
- 多个不冲突的 job 可以同时 active；冲突 request 留在 pending；
- 如果 update 的 missing dependency 或 acquire 的 unknown target 仍可能由 active/pending update 提供，则 **defer**，等 provider commit/fail 后重试；
- 计划错误（非 deferral）立即完成 handle 的 unexpected，并继续扫描；
- 已取消的 deferred request：计划派生后、准入前检查 stop token，直接完成 `operation_canceled`，不 dispatch、不调 producer；计划错误仍优先报告；
- admission 反复扫描直到一轮没有进展，以处理“前一个 request 被准入后，原本冲突的 request 变得可准入”的情况。

设计理由：deferral 让“先 acquire 后 upsert”这种顺序可以工作；claim 冲突避免同一子图并发 commit 交错；writes 取整个子图是保守但正确的，因为 commit 不是按节点增量的。

## 5. 执行

`detail::load_executor`：

- `build_execution_layout(plan)`：按 `load_order` 计算每个节点 depth = `1 + max(依赖 depth)`；materialized 依赖不约束 depth；同 depth 节点组成一波；依赖既不在 load 集也无 materialized input → `invalid_argument`。
- `async_evaluate_plan(plan, pool_scheduler, context)`：
  - 校验 stop token；null plan → `invalid_argument`；
  - 每波用 `execution::async_when_all(std::vector<task<void>>)` 并发执行同波节点；波屏障保证下一波读取完整结果；
  - 节点执行：查 definition/producer；按 definition 的命名依赖顺序组装 inputs（先查本 plan 结果槽，再查 materialized input）；缺输入 → `no_such_file_or_directory`；`co_await producer->execute(...)`；null 结果 → `io_error`；输出 kind 不等于目标 kind → `invalid_argument`；
  - 结果存在按 `load_order()` 下标的数组里，不并发修改 map；
  - 首个失败：`async_when_all` 停止并 join 同波兄弟，清空已产生 values，返回该错误；后续波不启动；
  - 取消：每个波前检查 stop；波运行中由 `async_when_all` 转发 stop token；最后一波结束后再检查一次，避免“已取消却报告成功”；
  - 进度：每完成一波调用一次 `on_progress(completed/total)`；空 plan 调用 `1.0`；
  - 永不 commit/publish/advance generation。

当前实现固定为波前策略；执行器抽象与 sequential/dag 策略是后续工作（见 [load-todo.md](load-todo.md) L28），实现前需要先更新本节与 `AGENTS.md` 的并发约束。

设计理由：依赖深度波前用静态 plan 换取简单、可证明的并发；波内无数据竞争（每个节点写自己的槽），波间有 happens-before；失败域是整条 task，符合“提交必须全有或全无”。

## 6. 提交

`load_coordinator::on_job_finished(sequence, result)`：

1. 持 coordinator mutex 找到 active job；断言 `running`；
2. 把 result 写入 job；如果有 error：`operation_canceled` → `cancelled`，其它 → `failed`，不 commit；
3. 否则置 `committing`，取 state unique lock，调用 `commit_plan(job)`；
4. commit 成功 → `completed`；失败 → `failed`，不改 state（除 merge 的 basic guarantee 风险）；
5. `active_.erase`；释放 coordinator lock；完成 handle；`pump()` 下一批。

`commit_plan`：

- plan 非空；result 的 values 必须**恰好覆盖** plan 的全部 load nodes（非空 plan 不能少、不能多、不能 null、不能是 non-load URI）；空 values 只允许空 load 集；
- update：`state_.graph.merge_sub_graph(plan->sub_graph())`；失败 → `invalid_argument`；成功后立即 `state_.graph.advance_revision()`，使本次 merge 写入的节点 revision 等于 graph revision；
- acquire：不 merge（plan 派生自已提交 graph），只发布，不改变 graph revision；
- 逐 URI `state_.slots.publish(target, data)`；分配失败 → `not_enough_memory`；
- 非空批次 `advance_generation()` 一次；空批次不推进；
- 当前**不是原子事务**：merge 先于 publish，且 merge/publish 都可能在中途失败；revision 在 merge 成功后已推进，generation 只在 publish 成功后推进；graph/slots/revision 可能部分改变。`TODO(transaction)` 记录在 `commit_plan` 中。

失败/取消/空 plan 的语义：

- 执行失败、取消、计划错误、prebuild 错误都不会 commit，也不会推进 revision 或 generation；
- 空 plan（例如 acquire 时目标已被并发发布）成功完成，不发布、不推进 generation；
- commit 失败通过 handle 的 expected value 报告（`not_enough_memory`/`invalid_argument`/`io_error` 等）。

## 7. job 生命周期与取消

`load_job_state`：`running → committing → completed`，或 `running → failed/cancelled`。

- `load_job` 是 coordinator active 记录：request、`shared_ptr<const load_plan>`、claims、`load_result`、与调用方共享的 completion state、state。
- queue 存 `pending_load{request, completion}`，不存 job/plan/claims；admission 后才创建 job。
- `handle::cancel()` 通过 completion state 的 stop token 协作取消：executor 在波前/波内观察，停止在飞 producer 并阻止后续波；已 deferred 的取消在下次 pump 的 admission 前检查。
- 取消是协作的：producer 若不响应 stop token，仍可能完成当前节点；executor 在波后检查并丢弃结果。
- 析构：coordinator 置 `closing_`，对每个 active job `request_stop()`，`scope_->close()`，然后 `join()`（阻塞）；未 active 的 pending 全部完成 `operation_canceled`。析构不得在 pool worker 上执行。

## 8. 锁顺序与所有权

硬约束：

1. **coordinator mutex → manager state mutex**，永不反向。
2. `pump()` 在 coordinator 锁内取 state shared lock 派生 plan；`on_job_finished()` 在 coordinator 锁内取 state unique lock 提交。
3. 在 coordinator 锁内 `task_scope::submit()`；提交只把 job body 延后到 pool，body 在锁释放后才运行，因此不会与 admission/close 交错。
4. 完成回调在 coordinator 锁释放后执行 `complete()` 与 `pump()`；`on_job_finished` 是 stdexec terminal callback，必须 `noexcept`，内部捕获所有异常并通过 handle 报告。
5. `task_scope` 由 coordinator 惰性创建并拥有；`default_scheduler()` 未初始化时 `make_scope()` 返回空，coordinator 转成 `not_initialized`；scope 构造抛出的 `system_error` 被转成错误码。
6. `scheduler::close()` 会取消/关闭/join 子 scope；manager 可以在 scheduler 对象之后析构，但不得与 `close()` 并发析构。

## 9. 不变量

1. pending 只存 intent + completion；plan/claims 在 admission 时从最新 state 派生。
2. active job 的 plan/claims 不可变；job 是 commit 的唯一数据源。
3. 不冲突的 job 可并发；冲突 job 串行等待。
4. 每条 load node 恰好执行一次，结果按 load_order 下标存放。
5. 同波节点并发；跨波有屏障；失败等待同波兄弟后停止，后续波不启动。
6. 整 plan 单一失败域：要么所有 load node 都有值并（成功时）提交，要么不提交。
7. 执行/计划/取消失败不 publish、不推进 revision 或 generation。
8. commit 前校验 values 与 load_nodes 完全一致；update merge 失败不 publish、不推进 revision。
9. 取消只在协作点生效；不保证 producer 立即停止。
10. update merge 成功后立即推进 graph revision；acquire commit 不推进 revision。
11. coordinator 析构后不再有 job 回调访问 manager state。

## 10. 明确不在本模块

- recipe 描述/图/参数解码：见 [recipe-design.md](recipe-design.md)。
- asset_data/lease/slot 存储语义：见 [asset-design.md](asset-design.md)。
- manager 门面与 acquire 需求登记：见 [manager-design.md](manager-design.md)。
- cache、dataflow 锁、多 closure、事务回滚、重试：见 [load-todo.md](load-todo.md)。
