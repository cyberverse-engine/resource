# resource 总体设计

> 状态：截至 2026-12-14，与 `src/` 当前实现对齐；`/tmp` 下 108 个 CTest 条目（107 个运行时用例 + 1 个编译失败用例）全部通过。
>
> 本文只描述**项目总体设计**：定位、分层、公开边界、跨模块数据流、锁与生命周期。单个模块的设计、实现现状和未完成工作分别记录在 `<module>-design.md`、`<module>-module.md`、`<module>-todo.md`。本文档集取代旧的 `docs/resource_model.md`、`docs/todo.md`、`docs/uri.md`，后三者已删除。

## 1. 文档索引

| 模块 | 设计 | 实现现状 | 剩余工作 | 职责 |
| --- | --- | --- | --- | --- |
| URI 身份 | [uri-design.md](uri-design.md) | [uri-module.md](uri-module.md) | [uri-todo.md](uri-todo.md) | `uri`、`uri_literal`、`uno`、`kind`、URI 错误分类、进程级 intern 注册表 |
| 资产模型 | [asset-design.md](asset-design.md) | [asset-module.md](asset-module.md) | [asset-todo.md](asset-todo.md) | `asset_data`、发布代际、`asset_slot`/`asset_slot_set`、`asset_lease`、`asset_set`/`snapshot` |
| Recipe 描述与图 | [recipe-design.md](recipe-design.md) | [recipe-module.md](recipe-module.md) | [recipe-todo.md](recipe-todo.md) | `desc::recipe`、producer params、格式解码/导入、`recipe_definition`、`recipe_node`/`recipe_graph`、graph-local revision |
| 加载与执行 | [load-design.md](load-design.md) | [load-module.md](load-module.md) | [load-todo.md](load-todo.md) | `producer_base`/`producer_registry`、请求、claims、plan、波前执行、commit、取消与进度 |
| Manager 门面 | [manager-design.md](manager-design.md) | [manager-module.md](manager-module.md) | [manager-todo.md](manager-todo.md) | `manager::state`、acquire/观察接口、recipe 提交、生命周期与锁顺序 |

约定：

- 文档中的“模块”是**逻辑模块**，不等于 CMake target。核心代码全部编进 `cyberverse::resource::static_lib`；格式层另有 `format_decoder`、`format_json`、`format_import`、`recipe_json` 可选 target。
- **不设 overall TODO**：每个模块的 `<module>-todo.md` 是剩余工作的唯一跟踪入口；`overall-design.md` 不维护任务清单。
- 设计文档说明“为什么这样设计、契约是什么”；实现文档只记录“当前代码已经落地了什么、边界在哪里”；TODO 文档只保留**该模块尚未完成**的工作。
- 代码是最终事实来源。修改公共 API、锁语义、生命周期或失败语义时，必须同步对应模块的 design/module/todo 三份文档；接口变更导致的过期描述应当删除，而不是保留“历史说明”。

## 2. 项目定位

resource 是 Cyberverse Engine 的**资源身份与数据模型库**，解决两个问题：

1. **身份**：用精确、可比较、可 intern 的 `uri` 标识一个资源；`uno` 提供紧凑的进程内唯一键；`kind` 提供 append-only 的资源种类目录。
2. **数据模型**：把不可变的资源值（`asset_data`）、需求声明（`asset_lease`）、发布表（manager slots + generation）、recipe 描述/定义/图，以及“按 recipe 依赖关系加载并提交”的协调逻辑组合成一套不依赖渲染器的 C++23 API。

resource **不是**：

- 渲染资源管理器：不创建 GPU 资源、不依赖 Diligent/render-core。
- 文件系统或资产管线：核心库不读文件系统、不做平台 IO；`recipe_json` 的 `parse_recipe_json_file` 只是配置文件的读取便利入口，解析结果仍是 `desc::recipe`，不进行资产 IO。
- 通用任务调度器：使用 `runtime::execution` 的 handle、stdexec 与线程池，但自己不实现线程池。
- 资源格式/缓存系统：持久化 cache、中间值 cache 仍是后续设计（见 [recipe-todo.md](recipe-todo.md)、[load-todo.md](load-todo.md)）。

一个明确的运行时约束：producer 只在 `manager` 构造时一次性全部注入；`detail::producer_registry` 之后不可变，不支持热注册/替换。definition/plan 中的 `producer_base*` 是非拥有的，registry 必须比它们活得久。

## 3. 分层架构与依赖

```
┌────────────────────────────────────────────────────────────────────┐
│ manager（公开门面）                                                 │
│  ├─ detail::producer_registry（不可变，先于 state 声明）             │
│  ├─ manager::state（私有嵌套）                                      │
│  │   ├─ detail::recipe_graph（已提交的 recipe DAG）                  │
│  │   ├─ detail::asset_slot_set（发布值 + 原子 generation）           │
│  │   └─ std::shared_mutex（同锁 graph + slots）                     │
│  └─ detail::load_coordinator（队列/准入/执行/提交/取消）             │
└───────────────▲───────────────────────────────▲────────────────────┘
                │                               │
   ┌────────────┴───────────┐       ┌───────────┴────────────────────┐
   │ 资产模型                │       │ recipe / load                   │
   │ asset_data（不可变值）  │       │ desc::recipe / params / formats │
   │ asset_lease（需求）     │       │ recipe_definition / graph       │
   │ asset_set / snapshot    │       │ load_request/claims/plan/job    │
   │ slot / asset_slot_set   │       │ load_executor / load_coordinator│
   └────────────▲───────────┘       │ producer_base / registry        │
                │                   └───────────▲────────────────────┘
                └───────────────┬───────────────┘
                       ┌────────┴────────┐
                       │ uri / kind / uno │
                       │ errc（身份层）   │
                       └─────────────────┘
```

依赖方向（构建与概念一致）：

- **identity**：`uri`、`uri_literal`、`uno`、`kind`、`errc` 只依赖标准库。
- **asset**：依赖 identity 与标准库；`asset_set` 额外依赖 runtime 的 `execution::handle`（仅作为 load 观察者类型）。
- **recipe**：依赖 identity；`desc::format_decoder` 额外依赖 Boost.Describe，`recipe_json` 额外依赖 Boost.JSON；核心 target 不链接 Boost。
- **load**：依赖 asset、recipe、identity、`runtime::execution`（handle、scheduler、task_scope、`async_when_all`）与 stdexec；`producer_base` 公开头直接命名 `stdexec::task`。
- **manager**：依赖以上全部，是唯一的组装点。
- 不依赖：render-core、Diligent、platform、UI、GLM；resource 不使用 `runtime::execution::scope_handle`。

CMake target：

| target | 内容 | Boost |
| --- | --- | --- |
| `cyberverse::resource::static_lib` | 核心库（identity + asset + recipe + load + manager） | 否 |
| `cyberverse::resource::format_decoder` | 头文件库，`desc::params_decoder<T>` / Boost.Describe 映射 | 是（Describe） |
| `cyberverse::resource::format_import` | 格式无关的导入诊断/结果类型 | 否 |
| `cyberverse::resource::format_json` | JSON reader + `producer_params` tag codec | 是（JSON） |
| `cyberverse::resource::recipe_json` | JSON 配置文档导入 | 是（JSON） |

选项：`CYBERVERSE_RESOURCE_WITH_FORMAT_DECODER`（默认 ON）、`CYBERVERSE_RESOURCE_WITH_JSON`（默认 ON，且要求 decoder ON）。关闭两者可构建纯核心库。

## 4. 公开 API 与内部边界

公开类型（`cyberverse/resource.hpp` 或显式可选头）：

| 类型/入口 | 头文件 | 所属模块 |
| --- | --- | --- |
| `uri`、`uri_literal`、`uno`、`kind`、`errc` | `uri.hpp`、`uri_literal.hpp`、`uno.hpp`、`kind.hpp`、`error.hpp` | URI |
| `asset_data`、`make_asset_data`、`cast`、`asset_data_impl_type` | `asset_data.hpp` | 资产模型 |
| `asset_lease` | `asset_lease.hpp` | 资产模型 |
| `asset_set`、`asset_set::snapshot` | `asset_set.hpp` | 资产模型 |
| `generation_type`、`initial_generation` | `version.hpp` | 资产模型 |
| `revision_type`、`initial_revision` | `version.hpp` | Recipe 图（graph-local） |
| `desc::recipe`、`desc::producer`、`desc::producer_params` | `desc/recipe.hpp` | Recipe |
| `desc::params_decoder<T>`（可选头，不在 umbrella） | `desc/format_decoder.hpp` | Recipe |
| `desc::parse_recipe_json*`（可选 target） | `desc/format/json/recipe_json.hpp` | Recipe |
| `producer_base` | `producer_base.hpp` | Load |
| `manager` | `manager.hpp` | Manager |

内部类型全部位于 `cyberverse::resource::detail` 和 `detail/` 目录：`asset_slot`、`asset_slot_set`、`recipe_node`、`recipe_graph`、`recipe_definition`、`load_request`、`load_claims`、`load_plan`、`load_plan_build`、`load_job`、`load_executor`、`load_coordinator`、`producer_registry`。

公开头与 detail 的边界处理：

- `manager.hpp` 按值持有 `detail::producer_registry`、`manager::state`（内有 `detail::recipe_graph`、`detail::asset_slot_set`），因此必须包含对应 detail 头；消费者不得命名或使用这些传递暴露的 detail 类型。
- `uri_literal.hpp` 为共享 constexpr 解析器包含 `detail/uri_syntax.hpp`；字面量类型本身不暴露任何 detail 类型。
- `detail::load_coordinator` 只前置声明，通过 `std::unique_ptr` 持有并在 `manager.cpp` 中析构，从而避免 `load_coordinator.hpp` 与 `manager.hpp` 的循环包含。

因此公开头包含 detail 的显式例外是 `manager.hpp` 与 `uri_literal.hpp` 两处；其余公开头只前置声明 detail 类型或完全不含 detail。

公开 API 的放置规则（按成员复杂度，而不是按类）：

- 默认特殊成员、平凡构造、单行访问器/观察者、单次加锁的读放在头文件内联（例如 `manager::get`、`asset_contains`、`asset_generation`、`recipe_revision`、`asset_count`，`asset_lease` 的 `size`/`contains`）。
- 带锁切换、分配、去重、多步状态、异步入口放在对应 `.cpp`：`manager.cpp`、`asset_lease.cpp`、`asset_set.cpp`、`detail/asset_slot_set.cpp`、`detail/recipe_graph.cpp`、`detail/recipe_definition.cpp`、`detail/load_plan.cpp`、`detail/load_plan_build.cpp`、`detail/load_claims.cpp`、`detail/load_executor.cpp`、`detail/load_coordinator.cpp`、`detail/producer_registry.cpp`、`desc/recipe.cpp`。
- `manager::get(range)` 与 `manager::compute_updates` 是受约束的模板，必须在调用点可见；函数体保持“一次加锁 + 一次遍历 + 填结果”。

## 5. 核心数据流

### 5.1 acquire：同步登记需求 + 异步按需加载

```
manager::acquire(uri/span)
  │  shared_lock：查 slot；命中则 lease.add（use_count++）
  │  miss → unique_lock：find_or_create + lease.add
  │  记录没有 published data 的目标
  ├─ 无缺失 → 返回 {lease, 已完成成功的 handle}
  └─ 有缺失 → 释放 state lock，提交 acquire load_request
        → coordinator::pump
            → build_acquire_plan（跳过已发布目标，取前向闭包）
            → derive_load_claims + 与 active job 冲突检查
            → 波前执行 producer
            → on_job_finished → commit_plan：publish 值 + generation++（非空批次）
```

关键点：

- 需求登记是**同步**的，不会创建线程；handle 观察后续加载。
- 已经发布数据的目标不提交请求，直接返回 attached success handle。
- 批量 acquire 对每个唯一 URI 只持有一条 lease 引用；缺失目标合并为**一个** acquire request（单一失败域）。
- acquire 不沿反向边扩展：它只保证“这些目标有值”，不重算依赖它们的其它节点。

### 5.2 upsert：描述 → 定义 → 校验 → 执行 → 提交

```
desc::recipe[]（wire 或程序构造）
  │ manager::make_recipe_definition（每个 recipe）
  │   ├─ make_uri：URI 文本/kind
  │   ├─ producer id 非空 + registry 查找
  │   ├─ 依赖名非空、URI 有效、无重复 URI、无自依赖
  │   ├─ source params → producer_registry::bind_params → producer.load_params
  │   ├─ recipe_definition 构造（排序/唯一性/kind/producer 校验）
  │   └─ producer.validate(version, params, declarations)
  └─ 批量：重复 target URI 拒绝；构造 load_request{update}
        → coordinator::pump
            → build_load_plan：候选图 overlay、缺失依赖/整图环检查、
                               dirty = changed + 传递 dependents、生成 closure/order
            → claims admission（与 active job 冲突则排队）
            → 波前执行 producer（按依赖深度分波）
            → commit_plan：校验产出覆盖 load_nodes；
                           update 合并 plan subgraph，并 advance_revision()；
                           publish 所有产出值；generation++
```

失败语义：`make_recipe_definition` 的同步错误写回 handle 的 `unexpected(error_code)`；`recipe_definition` 构造异常和 producer `validate()` 异常直接向调用方传播；计划/执行/提交失败通过 handle 的 expected value 返回。commit 失败不会推进 generation；update merge 成功后 revision 已推进，若后续 publish 失败则 revision 与 generation 不一致，当前 commit 不是原子事务（见 [load-todo.md](load-todo.md) 的 `transaction`）。

### 5.3 观察与快照

```
manager::get(uri)                 -> 当前 shared_ptr<asset_data>（不登记需求）
manager::get(range, out_gen)      -> uri→data map + 同一 shared lock 下的 generation
manager::compute_updates(held)    -> 指针身份不同的条目 + 同一锁下的 generation

asset_set::acquire(uri/span)      -> 合并 lease + map.try_emplace(uri, null)
asset_set::update()               -> compute_updates(data_) + 原地 insert_or_assign
asset_set::pin()                  -> 复制 map 到新的 immutable snapshot
```

`asset_set` 不是一致性边界；`asset_set::snapshot` 才是。pin 之后，旧版本的值由 `shared_ptr` 保持存活，后续 update/发布不会改变已 pin 的视图。

## 6. 状态、锁与并发

| 对象/路径 | 同步方式 | 说明 |
| --- | --- | --- |
| `manager::state::graph` / `slots` / `asset_slot::data_` | `manager::state::mutex`（`shared_mutex`） | 读接口取 shared；acquire miss、commit、未来 reaping 取 unique。graph 与 slots 始终同锁，保证“配置 + 数据”一次提交可见 |
| `detail::asset_slot::use_count` | `atomic<size_t>` | lease 构造/复制/merge/erase/析构只做原子加减，不访问 manager |
| `detail::asset_slot_set::generation_` | `atomic<generation_type>` | `manager::asset_generation()` 无锁读；commit 在 unique lock 内推进 |
| `asset_data` | 构造后不可变 | 并发 const 访问安全；非 const `cast` 的写访问需外部同步 |
| `asset_lease` | 无内部同步 | map 操作需单线程或外部串行化；需求计数是原子的 |
| `asset_set` | 无内部同步 | 单线程或外部串行化；snapshot 不可变、可复制、并发只读安全 |
| `detail::recipe_graph` / node revision | 无内部同步 | 由 manager state 锁串行；update commit 在 unique lock 内 merge 并推进 revision；manager 不暴露 graph |
| `load_coordinator::mutex_` | `std::mutex` | 保护 pending/active/closing_；**外锁** |
| `load_job::completion` | runtime handle state 内部同步 | stop token/进度/结果通过它跨线程传递 |
| producer 执行 | `default_scheduler()` 的 pool + coordinator-owned `task_scope` | 波内并发、波间屏障；scope 惰性创建，析构 join |
| `uri` registry | 128 个分片 `shared_mutex` + 原子 uno 计数器 | 不同文本并行注册/查找；进程级、永不回收 |

锁顺序硬约束：

1. **coordinator mutex → manager state mutex**，永不反向。`pump()` 在 coordinator 锁内取 state shared lock 派生 plan；`on_job_finished()` 在 coordinator 锁内取 state unique lock 提交。
2. job spawn 在 coordinator 锁内完成（`task_scope::submit` 只延后 job body），保证 admission 与 scope close 不交错；job body 在锁释放后才开始。
3. completion 回调（包括 `pump()`）只在 coordinator 锁释放后重入。
4. `asset_lease`/`asset_set` 不持有 manager state 锁；它们依赖 `shared_ptr<asset_slot>` 的生命周期和原子计数。
5. 不得在 worker 线程上析构 manager：coordinator 析构会 join 自己的 scope（阻塞），与 `scheduler::close()` 的约束相同。

## 7. 生命周期

| 对象 | 生命周期规则 |
| --- | --- |
| `uri` | handle 可平凡复制；指向的 `uri_parts` 活到进程结束；注册表不回收 |
| `asset_data` | 只由 `make_asset_data` 创建；不可复制/移动；由 `shared_ptr` 共享，最后一个持有者释放 |
| `asset_slot` | 由 `asset_slot_set` 以 `make_shared` 创建；lease 共享所有权，因此 lease 可以比 manager 活得久 |
| `asset_lease` | 只做需求计数；析构/erase 不释放数据、不移除 slot（回收留给未来 reaping） |
| `asset_set` | manager 必须比 set 活得久；set 持有 lease 和值 map；move-only |
| `asset_set::snapshot` | 拥有自己的 map（`shared_ptr<const map>`）与值；可复制、可跨线程只读、可比 set/manager 活得久 |
| `recipe_definition` | 不可变；`producer_base*` 非拥有，producer 所有者（manager 的 registry）必须比 definition/graph/plan 活得久 |
| `recipe_graph`/`recipe_node` | graph 拥有 node，地址稳定；graph 不可复制/移动；候选快照是独立的 owned graph；node revision 只在所属 graph 内有效 |
| `load_plan` | 不可变、move-only；拥有完整子图快照与 pinned 输入；可被 job/executor 共享 |
| `load_job` | coordinator 的 active 记录，按 submission sequence 索引；持有 plan/claims/result/completion state |
| `load_coordinator` | manager 私有持有，声明在 state 之后；析构时 stop → close scope → join → 完成剩余 pending |
| manager | 必须先于所有 `asset_set`、所有 `acquire` 调用；可在 `scheduler` 对象之后析构，但不得与 `scheduler::close()` 并发析构 |

## 8. 跨模块不变量

1. 同一精确 URI 文本永远映射到同一个 `uri_parts`/uno；不同文本 uno 不同；`no_uno` 永不分配。
2. `asset_data::kind()` 非 `undefined`，并与 `impl_` 的实际类型一致；`cast<K>` 只做 kind 比较 + `static_cast`，不使用 RTTI。
3. `asset_data` 只保存 kind/create_kind/impl；它不保存 revision、generation 或内容身份。
4. “同一已发布值” ⇔ 同一个 `shared_ptr<asset_data>` 指针；重新发布必然产生新指针。`compute_updates` 依赖指针身份。
5. manager generation 单调不减；每个**非空** commit 批次恰好推进一次。
6. lease 存活 ⇒ 对应 slot 的 `use_count() >= 1`；`use_count == 0` 只是回收的必要条件，当前不会自动回收。
7. `asset_set` 的键集只增不减；`loaded_count + missing_count == acquired_count`；snapshot 的键集等于 pin 时 set 的键集。
8. recipe graph 是无环有向图；每条边同时存在于 `dependents()` 与 `dependencies()`；`edge_count()` 等于所有 `dependencies().size()` 之和。
9. recipe revision 是 graph-local 的：node revision 只在其所属 graph 内有意义；`build_sub_graph`/load plan 子图从 `initial_revision` 开始，不复制 source revision。
10. `merge_sub_graph` 把所有 source 节点和本次新建节点标记为 `graph.revision() + 1`，target-only 节点保持旧值；merge 本身不推进 graph revision。
11. update commit 在 merge 成功后 `advance_revision()`，因此本次写入节点 revision == graph revision；acquire commit 不改变 revision。revision 与 generation 独立，且 revision 不是内容身份。
12. `recipe_definition` 的依赖名非空且唯一、依赖 URI 唯一、按 URI 文本排序；producer 非空；参数不得处于 source 状态。
13. `load_plan`：dirty ⊆ load ⊆ sub graph；每个子图节点都有完整 definition，且 definition 的 URI/kind/依赖与节点邻接一致；`load_order` 恰好是 load 集合的 dependency-first 顺序；非 load 依赖必须有非空 materialized input。整个 plan 是单一 all-or-none 失败域。
14. commit 只在执行成功后发生；update 合并子图，acquire 只发布值；执行/计划失败不改变 graph、slots、revision 或 generation。
15. 所有公开对象跨线程访问遵守第 6 节：manager 查询/acquire 可并发；lease/set 不内部同步；snapshot 只读安全。

## 9. 当前阶段能力边界

本节只描述“现在能做什么/不能做什么”，**不是 TODO 清单**；每项未完成工作的优先级、前置条件和验收方式见对应模块的 `<module>-todo.md`。

已实现（端到端）：

- URI 身份层（解析、intern、字面量、kind 目录、错误分类、分片注册、benchmark）。
- 资产模型：`asset_data` 工厂/cast、slot 存储、lease 需求计数与 merge、`asset_set` 跟踪与 snapshot、generation 原子读。
- recipe 描述/参数三态、Boost.Describe 解码、JSON 导入、`recipe_definition` 规范化、`recipe_graph` 节点/边/闭包/合并、graph-local revision。
- load：update/acquire 请求、候选图校验、plan 派生、claims 准入、波前执行、成功门控提交、发布/revision/generation、取消、进度、handle 错误。
- manager：`acquire`（同步需求 + 按需加载）、`get`/range `get`、`compute_updates`、`asset_contains`/`asset_generation`/`recipe_revision`/`asset_count`/`asset_use_count`、`spawn_upsert_recipe`、producer registry 注入、coordinator 管理。

尚未实现（跟踪入口见括号内的模块 TODO）：

- `reload` 请求（当前 `operation_not_supported`）。
- `recipe_graph::erase_node`（只有声明）。
- asset-data reaping（零需求时释放 data/slot）。
- recipe source/priority/cache/weight/declaration path、stage/候选子图 API。
- any_value/instance/中间 cache、dataflow 锁、多 closure/独立失败域、commit 事务回滚、重试与指标。
- load executor 策略化（抽象接口 + sequential/wavefront/dag；当前只有波前实现）。
- manager recipe 查询/编辑 API。

下游集成（不在 resource 仓库的 TODO 中）：

- `render-core` 的 `resource_compat.hpp` 仍引用旧的 `cyberverse/resource/binding.hpp`、`ref.hpp`、`uri_registry.hpp`，尚未迁移到当前 `asset_data_impl_type` + `manager`/`asset_set` API；迁移由 render-core 仓库跟进，resource 不保留旧头兼容层。

## 10. 构建、测试与维护

构建测试（必须在 `/tmp`，不要写入仓库）：

```bash
cmake -S . -B /tmp/cyberverse-resource-test \
  -DCYBERVERSE_RESOURCE_BUILD_BENCHMARKS=OFF \
  -DCYBERVERSE_STDEXEC_DIR="$PWD/build/_deps/stdexec-src" \
  -DFETCHCONTENT_SOURCE_DIR_RAPIDS-CMAKE="$PWD/build/_deps/rapids-cmake-src" \
  -DFETCHCONTENT_SOURCE_DIR_CATCH2="$PWD/build/_deps/catch2-src"
cmake --build /tmp/cyberverse-resource-test -j 8
ctest --test-dir /tmp/cyberverse-resource-test --output-on-failure
```

测试分层：

- **编译期契约**：`static_assert` 钉住类型形状（`asset_data` final/非多态/工厂/cast、manager API、graph/plan/claims/job/coordinator 签名、`erase_node` 仅声明等）。
- **运行时结构**：数据模型、lease/set、graph/definition/plan、coordinator 队列/提交/取消、executor 波前、格式解码/导入、URI 并发。
- **公开面串联**：`test/resource_flow_test.cpp` 用真实 JSON 配置 + fake producer 覆盖 upsert→acquire→asset_set→deferred acquire→参数解码失败。
- **RTTI-free**：`cyberverse_resource_rtti_free_probe` 以 `-fno-rtti` 编译包含 umbrella、工厂、cast、manager 的 TU。
- **编译失败**：`uri_literal_compile_fail` 期望非法 `_uri` 字面量编译失败。

当前规模（2026-12-14）：107 个 Catch2 用例 + 1 个编译失败用例；分布见各模块的 `*-module.md`。

Benchmark（URI 身份层，Release，`/tmp`）：

```bash
cmake -S . -B /tmp/cyberverse-resource-benchmark \
  -DCMAKE_BUILD_TYPE=Release \
  -DCYBERVERSE_RESOURCE_BUILD_TESTS=OFF \
  -DCYBERVERSE_RESOURCE_BUILD_BENCHMARKS=ON
cmake --build /tmp/cyberverse-resource-benchmark -j 8
/tmp/cyberverse-resource-benchmark/benchmark/cyberverse_resource_benchmarks
```

维护规则：

1. 修改一个模块时，先看该模块的 `-design.md` 契约，再改代码；改完同步 `-module.md` 与 `-todo.md`。
2. 新增公共 API 时更新 `src/CMakeLists.txt`、umbrella（如适用）、`README.md`、`resource/AGENTS.md` 和本索引。
3. 未完成行为在代码声明/实现处保留 `// TODO(<topic>): ...`，并在对应模块 TODO 文档中给出验收方式；不要用文档 TODO 代替代码 TODO。
4. 文档中的引用使用相对路径；新增模块时同时新增 design/module/todo 三份文档并更新第 1 节索引。
