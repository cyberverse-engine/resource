# 加载与执行 TODO

> 模块：加载与执行（producer/请求/claims/plan/执行/提交/取消/进度）
>
> 设计见 [load-design.md](load-design.md)；实现现状见 [load-module.md](load-module.md)。
>
> 优先级：**P0** 阻塞主线；**P1** 功能/正确性；**P2** 优化/可观测性。已完成项不在此列出。
>
> 2026-12-29：`asset_data` bridge 已删除；load plan/result/executor 与 producer
> 均为 owner-only。以下剩余项中的 acquire/asset 表述均指内部 load-only 语义或
> 历史设计，不再是公开 manager API。

## P0：事务与失败域

### L1 gated 范围与 failure domain

- **现状**：整个 `load_plan` 单 all-or-none failure domain；没有多 load closure、独立失败域或共享 intermediate 的提交归属。
- **要做**：定义 gated 范围（当前正在加载的节点）；决定多个 terminal/closure 是合并失败域还是允许隔离；共享 produced intermediate 必须有明确失败/提交语义。
- **验收**：部分成功 API 不提前暴露；失败域边界有测试；共享节点不会重复执行/重复发布。

### L2 事务流水线

- **要做**：明确 stage→admission→execution→commit 的顺序与锁边界；commit 只在 execution 成功后；update 应用 graph delta，load-only 只发布；预分配 commit 所需对象。
- **验收**：执行失败/取消不 commit；commit 失败不留半更新；执行期间不持 manager 大锁。

### L3 batch all-or-none 与失败分类

- **要做**：用户取消/超时/外部 IO 失败是否使整个 batch 失败；区分“事务失败”和“单 terminal 可重试失败”；当前先保持 all-or-none。
- **验收**：每类失败有明确错误码与测试；不因单 terminal 失败产生部分可见发布。

### L4 旧 graph / old instance 可见性

- **要做**：commit 成功前旧 graph/instance 保持可见；失败/取消保留 last-known-good；未执行节点的 graph 变更随 batch 提交，后续加载失败按普通失败处理（在 gated 范围定义内）。
- **验收**：失败后 typed `get<T>`/anchor snapshot 看到旧值；旧 instance 不被回收。

### L5 graph delta 与 base epoch

- **要做**：commit 基于当前 graph 校验 base epoch 并合并 delta；不能拿执行前整图快照覆盖执行期间其他不相交更新；校验失败重试/失败语义。
- **验收**：不相交更新可合并；重叠更新明确串行/失败；base epoch 变化有测试。

### L6 commit 原子性与回滚

- **状态（2026-12-30）**：暂不单独设计；并入后续多版本数据/graph 存储重写，见
  [next-todo.md](next-todo.md) §0.2。当前接受 commit 的 basic guarantee，不在
  本轮增加 staged rollback。
- **现状**：`commit_plan` 先 `merge_sub_graph` 再 `publish`；merge 预检后 apply 只给 basic guarantee，publish 中途 `bad_alloc` 会留下部分 slot；generation 不推进但 graph/slots 可能部分改变。`TODO(transaction)` 在 `commit_plan` 中。
- **要做**：定义预分配、回滚或“先验证后交换”的提交事务；失败注入测试；旧 graph 仍可用。
- **验收**：merge/发布失败不会留下半更新 graph/slots；generation 只在完整成功后推进。

### L7 多 closure / 共享 intermediate 的提交归属

- **现状**：共享 produced intermediate 节点在一个 plan 内只执行一次；跨 plan 的失败/提交语义未定义。
- **要做**：在 L1 的 gated 范围定义下，明确共享节点由哪个 closure 提交、失败是否传播、是否允许重复执行；与 cache pin 的关系。
- **验收**：并发 closure 不重复执行/发布同一节点；失败传播有测试。

## P0/P1：求值与中间值

### L8 求值流水线

- **现状**：producer `execute` 返回 `shared_ptr<const shared_owner>`，输入为 `producer_input{name, kind, owner}`；load executor 的结果槽也是 owner，不再包装 asset_data。commit 只把 terminal 输出发布到唯一 slot table；intermediate 输出只保留在 plan 内，公开 load 不接受 intermediate target。没有 intermediate cache/any_value 层。
- **要做**：定义 stage→execution→any_value→（terminal commit）instance 的数据流；所有被求值节点 materialize any_value；intermediate 不进 manager asset 表。
- **验收**：terminal 与 intermediate 双角色节点可复用已发布 terminal 的 any_value，不隐式增加 demand；执行失败不发布。

### L9 terminal/intermediate 规则

- **要做**：显式 role 规则：load target 只接受 committed terminal；anchor 可绑定任意合法 URI，但 intermediate/未知 URI 保持 unbound 且不触发 load；terminal 作为依赖时复用已发布 instance，不隐式发布/加 demand。
- **验收**：role gating 测试；role 变更只影响 requestability，不改变值身份或触发重新求值。

### L10 求值/payload 扩展

- **现状**：producer 基本是唯一求值路径；没有 recipe 表达式/payload 级求值。
- **要做**：按需定义 recipe payload/expression、producer 与 payload 的组合方式；避免提前把 cache/transaction 绑定到未定的 payload 模型。
- **验收**：有独立设计文档与最小测试，不与 any_value/instance 混淆。

## P1：dataflow 锁

### L11 读写集合

- **要做**：`read = {(uri, revision)}`、`write = {(uri, revision)}`；write 包含 intermediate 和 terminal，不只是发布值；revision 必须在申请锁前可取得。
- **验收**：事务声明的读写集与 plan 实际访问一致；role/metadata-only 变更不进入值锁。
- **依赖**：graph-local recipe revision（见 [recipe-design.md](recipe-design.md) 5.4；已实现）。

### L12 冲突矩阵与锁键

- **要做**：按 URI 建立锁，记录 reader/writer 的 revision；同 URI 同 revision 可合并/读，不同 revision 串行；写-写不同 revision 有序；采用规范化顺序避免交叉等待。revision 是 graph-local 的，跨 graph/cache 时不得把它当内容身份。
- **验收**：冲突矩阵测试覆盖读读/读写/写写/同 revision/不同 revision；不出现读到未提交值。

### L13 等待、取消、公平性

- **要做**：等待不阻塞 strand、不持 manager/cache 锁；可取消；超时/公平队列；等待后重新校验 base epoch/revision，必要时重建 candidate/重新申请锁。
- **验收**：长加载不饿死后续请求；取消等待不泄漏 pin；base 变化后旧 candidate 不会执行。

### L14 生命周期与外部源

- **要做**：`shared_ptr<const any_value>` + pin 保证生命周期；所有写者参与协议；外部文件/网络源必须版本化（source lock/不可变快照）；bindless asset 有 value identity。
- **验收**：shared_ptr 只解决生命周期，不承担版本语义；外部源变化能触发重新求值或新的 source 版本。

### L15 与 graph/manager 锁的关系

- **要做**：dataflow 锁保护值/版本，graph 全局锁保护结构与 commit；锁顺序固定为 dataflow → cache pin → manager 大锁，永不反向；明确 commit 合并 delta 与 base epoch 校验。
- **验收**：不相交 graph commit 可与执行并行；重叠值串行；无锁顺序反转。

## P1：Intermediate cache

### L16 key 与范围

- **要做**：key 至少 `(cache_domain, uri, revision)`；revision 只在同一 graph 内保证更新可区分，跨进程/持久化 cache 的额外身份规则另行设计。明确 intermediate 默认进 cache、terminal 用已发布 instance/可选 cache 的策略。
- **验收**：同 revision 命中、不同 revision 不串用；bindless asset 有独立身份规则。

### L17 数据结构与 pin

- **要做**：分片/分段 map、`shared_ptr<const any_value>` 持有、pin 生命周期（请求 admission→完成/取消）；queued pin 超时/配额。
- **验收**：pin 防止淘汰；请求取消释放 pin；缓存条目无泄漏。

### L18 字节预算与淘汰

- **要做**：每个 any_value 的 `weight_bytes`；LRU + 字节预算为主，TTL 辅助；淘汰优先级：过期非 pinned → speculative → 普通 LRU；active revision set 只做辅助，不强制立即删。
- **验收**：预算不超限；命中率/淘汰指标可观测；大对象不会挤爆。

### L19 speculative / abandoned / in-flight

- **要做**：speculative pin、失败/取消后的清理；同 revision in-flight 去重；cache 未命中时等待/合并。
- **验收**：并发同 revision 只计算一次；失败不留下永久 pin；重试可复用已成功内容。

### L20 cache policy 与 commit

- **要做**：per-recipe cache policy（none/normal/expensive）；commit 成功不 promote key；terminal any_value 可选缓存；持久化 cache 单独设计。
- **验收**：cache policy 生效；失败 commit 的中间产物可被重试复用；cache 与 asset 发布语义不混淆。

### L21 cache 指标

- hit/miss、in-flight 合并、pin/evict、字节占用、speculative、淘汰原因；与 L24 统一。

## P1/P2：失败、取消、重试与可观测性

### L22 失败分类与错误码

- **要做**：统一 config/stage/plan/producer/execution/cancel/reaping 的错误域；稳定错误码；区分可重试与终态失败；错误消息/路径。
- **验收**：handle/anchor/manager 的失败语义一致；测试覆盖每类。

### L23 取消语义补全

- **现状**：coordinator 已支持 stop token、deferred cancel/admission 检查。
- **剩余**：等待 dataflow lock/cache pin 的取消；取消后 pin/临时 any_value/speculative cache 清理；取消与 commit 竞争。
- **验收**：取消不执行后续波、不 commit、不泄漏；等待阶段可取消。

### L24 重试/回退

- **要做**：失败 job 的重试/backoff、旧 instance fallback、speculative 清理；重试时 revision/candidate 重算；不重放已成功节点。
- **验收**：瞬时失败可重试；永久失败不无限重试；旧值优先策略符合 L4。

### L25 可观测性

- **要做**：指标：queue depth、active jobs、stage/plan 时间、producer 时间、cache hit/miss/evict/bytes、dataflow waits、失败分类、reaping；事件/日志/trace 关联 submission sequence/URI/revision。
- **验收**：关键路径可诊断；指标不改变热路径语义；文档列出字段。

### L26 公开进度 API

- **现状**：公共 handle 已暴露 `progress()`（0..1）与 `status()`；executor 的 per-wave 回调经 completion state 更新这个标量。没有 phase/每波详情或订阅 API。
- **要做**：决定是否需要 phase/更细粒度进度或订阅接口；保持与取消/失败一致，进度只前进不倒退。
- **验收**：订阅/轮询不阻塞 coordinator；进度只前进不倒退；不重复已有 `progress()`。

## P1：API 清理

### L27 reload 请求

- **现状**：`load_request_kind::reload` 在 `pump()` 中直接返回 `operation_not_supported`；`load_request.hpp` 有 `TODO(load-reload)`。
- **要做**：决定实现（forced reload 的 plan/claims 派生、跳过 published 的规则）或删除入口/枚举；不要永久占位。
- **验收**：实现有 plan/claims/commit 测试；删除则 API/文档/测试同步。

## P1：执行器策略化

### L28 load executor 抽象与三种实现

- **现状**：`detail::load_executor` 只有波前实现（`build_execution_layout` + `async_when_all`），`load_coordinator::spawn_job_locked()` 直接调用 `async_evaluate_plan`；没有执行器接口，也没有策略选择/对比入口。
- **要做**：
  - 抽象执行器契约：输入为 `shared_ptr<const load_plan>`、`pool_scheduler`、`load_execution_context`（stop token + progress），输出为 `stdexec::task<load_result>`；保持“单 plan 单一失败域、成功才提交、取消不启动后续工作”的语义。接口可以是虚基类或模板 policy，但 coordinator 不应依赖具体执行器。建议命名：`detail::load_executor` 基类/接口，`sequential_load_executor`、`wavefront_load_executor`、`dag_load_executor`。
  - **sequential**：纯线性加载器；按 coordinator 的 submission/FIFO 顺序一次只执行一个 job，job 内按 `load_order()` 逐节点执行，不做波内/节点间并发。用于确定性调试与 baseline。实现前需明确 job 级串行由 coordinator 串行 admission 还是执行器内部队列保证。
  - **wavefront**：当前实现，按依赖深度分波、波内 `async_when_all`、波间屏障；迁移到统一接口后行为保持不变。
  - **dag**：完全基于 DAG 的调度；节点完成后立即把 ready 的 dependents 投入执行，不设波屏障，也不等待同波其它节点；需要就绪队列、在飞节点计数、并发上限、失败时停止启动新节点并等待在飞节点。首个 producer 失败仍使整 plan 失败，不 commit。
  - 策略选择：决定编译期 policy 还是运行时枚举；默认保持 wavefront，不改变现有行为。若运行时可选，需要评估 coordinator 配置/构造参数与 ABI 影响。
- **前置/风险**：当前 `load-design.md` 与 `AGENTS.md` 明确“波前是当前唯一实现，不要无设计地加入 per-node dynamic `when_all`”。实现前先更新 load-design 与 AGENTS，明确 DAG 调度的并发上限、就绪公平性、失败/取消边界和观测指标。
- **验收**：三种执行器共用同一套契约测试（结果完整且按 `load_order()` 返回、首错/取消、空 plan、进度、materialized inputs、失败不 commit）；coordinator 可切换且默认行为不变；提供 sequential/wavefront/dag 的延迟与吞吐对比 benchmark，并记录适用场景。

## 待定决策

| # | 决策 | 选项/建议 |
| --- | --- | --- |
| 1 | gated 范围与 failure domain | 当前单 plan all-or-none；是否允许多 closure 隔离，共享 intermediate 归属需先定 |
| 2 | 批量提交失败策略 | 用户取消/超时/IO 失败是事务失败还是单 terminal 失败；当前保持 all-or-none |
| 3 | cache 预算/持久化 | LRU+字节预算+TTL 先做；persistent cache 与环境指纹后置 |
| 4 | dataflow 锁范围 | 建议覆盖所有值写者；role/metadata-only 走 graph 锁；bindless/external source 需 identity |
| 5 | any_value 公开程度 | 若外部 producer/loader 需要 cast/pin，至少公开只读 cast 与 identity；否则 detail |
| 6 | terminal/intermediate 双角色 | 公开 load/anchor 只 terminal；terminal 作为依赖复用已发布 instance，不隐式 demand |
| 7 | 可观测性字段 | 是否需要公共 metrics API 或仅内部 diagnostics |

## 测试补充

- **P0 transaction**：commit all-or-none、执行/提交失败注入、旧 instance 可见性、generation 单调、多 closure/共享 intermediate。
- **P0 any_value/instance**：materialize/复用、terminal-intermediate 双角色、payload 不可变、cast。
- **P1 executor**：sequential/wavefront/dag 共用契约测试（结果顺序、失败域、取消、空 plan、进度、并发上限）、策略切换与延迟/吞吐 benchmark。
- **P1 cache**：pin/hit/miss/in-flight 合并、字节预算、LRU/TTL/speculative、失败/取消清理、并发。
- **P1 dataflow**：冲突矩阵、等待/取消/公平性、锁顺序、base 重校验、外部源版本化。
- **P2 stress/长稳**：多 terminal 并发、cache 压力、reaping、manager/scheduler 生命周期。
