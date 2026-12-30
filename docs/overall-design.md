# resource 总体设计

> 状态：截至 2026-12-30，与 `src/` 当前实现对齐。`asset_data`、
> `make_asset_data`、`create_kind`、legacy `asset_slot`/`asset_slot_set` 已删除；
> manager 只保留一张 owner-only `slot_table`。producer、load plan、load result 和
> executor 都传递 `shared_owner`，recipe URI/definition 单独提供 kind。
> `manager::stats()` 与集合 `stats()` 返回 `anchor_statistics` 值快照；加载
> 只通过显式 `spawn_load()` 提交并返回 `load_handle_type`。slot 不保存任何加载
> 状态，加载进度、完成和失败只由请求句柄报告。
> 公开 `acquire`、generic `get(uri)`、range `get`、`compute_updates`、
> `asset_count`、`asset_contains`、`asset_generation` 已退役；保留 typed
> `get<T>(uri)` 与 `use_count(uri)`。prepared frame state、reload、intermediate
> cache 和 recipe 查询/编辑仍待实现。

## 1. 文档索引

- URI 身份与 kind：[uri-design.md](uri-design.md)、[uri-module.md](uri-module.md)
- 共享引用、anchor、slot 与版本：[anchor-design.md](anchor-design.md)
- 消费侧集合、snapshot、prefetch 与 anchor 统计：[resource-set-design.md](resource-set-design.md)
- 加载与执行：[load-design.md](load-design.md)、[load-module.md](load-module.md)
- manager 门面：[manager-design.md](manager-design.md)、[manager-module.md](manager-module.md)
- 已完成/剩余重构项：[next-todo.md](next-todo.md)

`asset-design.md`、`asset-module.md` 和 `asset-todo.md` 记录已退役的
asset-data 模型及其历史约束；当前实现以本页和各模块现状文档为准。

## 2. 项目定位

`resource` 提供：

1. 精确、可比较的资源身份（URI、kind）与 recipe 描述；
2. 类型擦除但可类型检查的共享内容所有权；
3. 稳定逻辑资源槽位、强需求 anchor、固定版本 snapshot 和 anchor 统计；
4. recipe graph、producer 执行、加载计划与成功门控提交。

`resource` 不拥有 GPU 派生、渲染资源、任务线程池或渲染帧调度。GPU 绑定、
上传和帧准备留在 render-core；调度器由 runtime 提供；应用负责初始化
`runtime::execution::default_scheduler()`。

## 3. 分层架构与依赖

```text
应用 / render-core / 其他下游
  │
  ├─ shared_handle<const T> / view<T>      固定版本的消费句柄或借用
  ├─ anchor_handle / anchor_set            稳定逻辑需求
  ├─ snapshot                              固定版本切面
  ├─ prefetch_set                          预取需求与 anchor 资源统计
  ├─ load_handle_type                      单次加载请求的进度/完成/失败
  └─ manager                               身份、加载、发布、查询
        │
        ├─ manager::state: recipe_graph + state mutex
        ├─ detail::slot_table: owner-only slots + table mutex
        ├─ producer_registry
        └─ detail::load_coordinator
              ├─ load_plan / load_claims / load_job
              ├─ detail::load_executor（按依赖深度分波）
              └─ slot publish（只发布 terminal）
```

依赖方向：

- `resource` → `runtime`（`execution::handle`、stdexec、task scope）；
- `render-core` → `resource`；
- `resource` 不依赖 Diligent、platform、UI 或 GLM；
- core 目标不依赖 Boost，描述格式读取器是可选目标。

## 4. 公开 API 与内部边界

公开消费面：

- 身份：`uri`、`uri_literal`、`kind`、`uno`、`errc`；
- 引用：`shared_owner`、`shared_handle<T>`、`view<T>`；
- 生命周期与观察：`anchor_handle`、`snapshot`、`anchor_set`、
  `prefetch_set`、`anchor_statistics`、`load_handle_type`；
- 配方与执行：`desc::recipe`、`producer_base`、`manager`。

`manager` 的公开职责：

- anchor：`make_anchor()`、`make_anchor(uri)`、`adopt`、`publish`、`query`；
- 加载与维护：`spawn_load`、`pin`、`reap_pending`；
- 观察：`get<T>(uri) -> shared_handle<const T>`、`use_count`、
  `recipe_revision`；
- 配方：`spawn_upsert_recipe`。

内部类型：

- `detail::slot` / `detail::slot_table`：稳定槽位、当前版本、anchor owner 计数、
  pending-release；
- `detail::recipe_node` / `recipe_graph` / `recipe_definition`；
- `detail::load_plan` / `load_request` / `load_claims` / `load_job` /
  `load_result` / `load_coordinator` / `load_executor`；
- `detail::producer_registry`。

`asset_data`、make/create 元数据和 legacy 双表已删除，不得以新名称重新引入。

## 5. 核心数据流

### 5.1 anchor 需求、加载与观察

```text
make_anchor(uri)
  ├─ 只校验 URI 合法性；取得/创建稳定 URI slot，增加 anchor owner
  ├─ 不提交 load；未知/intermediate/terminal 都只建立稳定绑定
  └─ 后续 terminal commit 直接发布到既有 slot，anchor 无需重建

anchor_set::replace(...) / prefetch_set::insert(uri)
  └─ 持有 owning anchors，建立硬性 demand

manager::stats(anchors) / anchor_set::stats() / prefetch_set::stats()
  ├─ 返回调用时刻的 anchor_statistics（total/ready/missing）
  └─ 不增加 owner、不启动加载、不读取加载状态

manager::spawn_load(uri) / spawn_load(span<uri>)
  ├─ 显式提交一个 load-only request，返回 load_handle_type
  ├─ 不创建 anchor/demand；不在任何 slot 记录请求或结果
  └─ 空批次成功；无效 URI 返回 invalid_argument；未知/intermediate 由请求 handle 报错
```

`stats()` 返回 `anchor_statistics` 值快照：bindless anchor 也参与，空/foreign
anchor 忽略，重复 anchor 按稳定 slot 去重；它不增加 owner，也不读取加载进度、
失败或等待状态。统计只反映调用时刻的 slot table，发布或释放后再次调用即可。

anchor 绑定本身不会触发加载；尚未发布当前版本的 anchor 计入 missing，显式
spawn_load 或后续 terminal commit 发布后变为 ready。加载进度、完成、取消和
失败只存在于 `load_handle_type`；slot 不保存这些状态。调用方直接决定传给
`spawn_load()` 的 URI，因此也不存在基于 slot 的已有请求去重。

### 5.2 upsert：描述 → 定义 → 计划 → 执行 → 提交

```text
desc::recipe
  → manager::make_recipe_definition()
      ├─ URI/kind、依赖、producer 解析
      ├─ 参数绑定与 producer validate
      └─ recipe_definition
  → load_coordinator::spawn_load(update)
      ├─ pump: build_load_plan、claims 与冲突准入
      ├─ 按依赖深度分波执行 producer
      └─ 成功后 commit: merge graph + publish terminal owners
```

load-only request 只发布目标 terminal 输出，不合并 graph。失败或取消不发布
任何值；update 只有成功执行后才合并 graph。两种提交都在 manager state
unique lock 下进行，slot publication 使用独立的 slot-table 锁。

### 5.3 读取与快照

- `get<T>(uri)` 从 slot-table 当前 owner 构造 `shared_handle<const T>`；不创建
  slot、不增加 demand、不固定未来更新。
- `snapshot` 在 pin 时固定每个 anchor 的当前版本；`resolve<T>` 做类型 token
  检查。snapshot 不拥有 demand，但持有的 owner 保持版本存活。
- 最后一个 anchor owner 释放只把 slot 放入 pending-release；后续
  `manager::pin()` 或 `reap_pending()` 执行回收。URI slot 保留身份并清除当前
  版本；bindless slot 在无 owner 时被移除。

## 6. 状态、锁与并发

- manager state mutex 只保护 committed recipe graph。
- slot-table mutex 保护 slot 当前版本和回收队列。
- 锁顺序固定为 coordinator mutex → manager state mutex → slot-table mutex；
  禁止反向获取。
- anchor 的 owner 计数是原子量；最后一个 owner 释放通过 intrusive pending list
  排队，不分配、不在 table 锁内析构资源。
- `stats()` 与 `get<T>` 可并发查询；`stats()` 在 table 锁内读取当前版本，
  发布的 `shared_owner` 由 slot 和已返回的共享句柄保持有效。

## 7. 生命周期

- manager 必须比调用、anchor 的请求/查询以及加载句柄创建过程活得久。
- anchor_handle 持有 slot 强引用，但不持有 manager 门面；slot 通过弱引用定位
  table。
- snapshot、shared_handle、shared_owner 可以比 manager 更久，并保持具体版本。
- coordinator 析构会请求取消、关闭 task scope 并 join 所有 job；scheduler 的
  `close()` 也持有 live scope 的共享状态并排空子 scope。两条路径可以并发，
  join 由共享 scope 串行化，因此 manager 可晚于 scheduler 对象析构，也可与
  `scheduler::close()` 并发析构。
- 加载在 runtime scheduler 上运行；调用者必须初始化默认 scheduler。manager
  可以先于 scheduler 初始化构造，实际提交时报告初始化错误。

## 8. 跨模块不变量

1. URI 是身份，kind 属于 URI/recipe；shared_owner 只携带具体 C++ 类型 token。
2. 类型化访问只做 token 检查，不基于 kind 猜测类型，不依赖 RTTI。
3. anchor 是 demand 的唯一权威；loading handle 和 snapshot 都不是 demand。
4. terminal 才进入 URI slot；intermediate 只在 plan 内流转。
5. 旧版本不原地修改；旧 snapshot/handle 继续保活。
6. load handle 记录的是观察信息，不是内容版本；内容版本只存于 slot 当前版本、
   snapshot 或 shared_handle。
7. 加载失败/取消不得发布半更新；失败只由 load handle 报告，不写入 slot；旧当前
   版本仍可被 snapshot 使用。
8. 所有构建与测试产物位于 `/tmp`，不进入仓库。

## 9. 当前能力边界

已实现：

- URI/kind、shared owner/handle/view、bindless 与 future/terminal URI anchor、snapshot、
  anchor_set/prefetch_set；
- owner-only load plan/executor/result、producer 输入输出、claims 准入、波前
  执行、取消、进度、成功门控 graph commit 和 terminal publication；
- `anchor_statistics`/`stats()` 的 anchor 资源统计，以及 `load_handle_type` 的
  请求进度、完成和失败观察；
- render-core scene mesh cache 的 anchor_set + snapshot 消费路径，以及
  SRB/compute/texture 绑定的 shared_owner 边界；
- bindless/URI slot 的 pending-release 与 `reap_pending`。

尚未实现或仍受限：

- recipe reload、intermediate cache、多个独立失败域；
- prepared frame state 的帧边界发布与复用策略；
- recipe 查询/编辑 API；
- commit merge/publish 的完整原子事务与失败回滚暂缓，并入后续多版本数据/graph
  存储重写（已有 TODO(transaction)）；
- 每帧资源派生/GPU 工作不在 manager 锁内执行，由上层准备流程负责。

## 10. 构建、测试与维护

```bash
cmake -S . -B /tmp/cyberverse-resource-test \
  -DCYBERVERSE_RESOURCE_BUILD_BENCHMARKS=OFF
cmake --build /tmp/cyberverse-resource-test -j 8
ctest --test-dir /tmp/cyberverse-resource-test --output-on-failure
```

模块状态和待办以 `*-module.md`、`*-todo.md` 为准；改动公开 API、锁、生命周期
或提交语义时，必须同步更新本页与对应模块文档。
