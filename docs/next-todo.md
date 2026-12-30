# 资源抽象层重构 TODO

> 状态（2026-12-30）：`shared_owner`、`shared_handle<T>`、`view<T>`、
> owner-only slot table、typed read、anchor_set/prefetch_set、anchor 统计和
> owner-only load pipeline 已实现；`asset_data`、make/create 元数据、legacy
> `asset_slot_set` 及公开 `acquire`/generic get/range get/`compute_updates` 已退役。
> `loading_handle`、`manager::loading/load` 以及 slot 内的加载状态均已删除。
> resource 默认 CTest **114/114**、core-only **92/92**，render-core 默认
> **132/132**、GPU 非窗口 **130/130**、window smoke **2/2** 均通过。
>
> 当前剩余工作以 §0 为准。§9–§14 及下方时间线保留为历史记录，其中的旧
> API 名称和未勾选状态不代表当前实现。

## 0. 当前剩余工作（2026-12-30）

当前公开 API 已覆盖 render-core 现有 scene mesh 路径所需的
`make_anchor()`/`spawn_load()`/`pin()`/`snapshot` 与 `stats()`；没有必须修改 API
才能继续 render-core 的阻塞项。`manager` 与 `scheduler::close()` 的并发析构边界
已在本轮解决并补测试。

### 0.1 建议在继续 render-core 前完成

1. [ ] **recipe 查询/编辑/删除 API（P1）**
   - manager 目前只有 `recipe_revision()` 和 `spawn_upsert_recipe()`，不能枚举、
     查询或编辑 committed recipe。
   - `recipe_graph::erase_node(uri/span)` 只有声明和 `TODO(recipe-graph)`，
     需要与 source removal、anchor 兼容及角色变更一起设计；实施项见
     [recipe-todo.md](recipe-todo.md) R1–R7。
   - 建议线程安全模型（待确认）：
     - 查询在 manager state 的 shared lock 下生成带 revision 的不可变值快照；
       不返回 graph 内部指针，批量查询以同一个 revision 为一致性边界。
     - 编辑/删除不直接修改 graph，而是像 upsert 一样进入 coordinator 请求队列；
       携带 `expected_revision`/基础快照，commit 时在 state unique lock 下校验，
       revision 变化则返回冲突，不做静默 last-writer-wins。
     - 执行/准备阶段不持 graph 锁；活跃数据请求与新编辑共用 admission claims，
       确保被编辑/删除节点的运行中 load 不与新定义交叉提交。
     - 删除级联由 recipe graph 负责；涉及 live anchor 的 terminal slot 仍按现有
       role-change 规则拒绝或延后，不能静默破坏 anchor 的稳定身份。

### 0.2 后续架构任务：多版本数据与图存储重写（P2，当前不做）

- [ ] 重写多版本数据与 recipe graph 的存储，目标是：
  - 逻辑线程和渲染线程以极低成本读取最新值；
  - 更新过程本身具备清晰的线程安全保证；
  - 数据淘汰由存储层驱动，不依赖渲染线程周期性调用 pump。
- [ ] commit 原子性并入这次存储重写处理：当前 `commit_plan()` 先
  `merge_sub_graph` 再逐个 `publish`，失败可能留下部分 graph/slot 更新，见
  `TODO(transaction)`。先保留现状，不在本轮设计 staged rollback；重写时一起
  定义版本切换、提交/回滚和 generation 推进规则。

### 0.3 可延后，不阻塞 render-core

- [ ] 多 failure domain、部分成功、共享 intermediate 归属，以及 intermediate
  cache（[load-todo.md](load-todo.md) L1–L5、L7–L21）。
- [ ] `anchor_set::pin()` 已有显式路径，但在 table generation 和成员均未变化时
  复用已有 snapshot 的缓存策略仍未实现。
- [ ] 大规模 `spawn_load(span)` 的 plan/claims/commit 成本 benchmark 与分块策略。
- [ ] 最后一个 owner 释放后取消仍运行中的 URI load；当前只能由持有
  `load_handle_type` 的调用方显式 `cancel()`。
- [ ] bindless 资源是否需要独立内容身份、稳定 token 或“每次 publish 都是新版本”
  的正式契约（`asset-todo.md` A3）。
- [ ] 更细粒度的 load 诊断/阶段进度，以及 table/snapshot 级 generation 观察入口。
- [ ] reload 实现排在最后：`load_request_kind::reload` 当前始终返回
  `operation_not_supported`，见 `TODO(load-reload)`（[load-todo.md](load-todo.md)
  L27）；这是高级功能，暂不实现。

### 0.4 不属于 resource 的前置工作

R4 的 Diligent helper、R5 的 material/SRB 消费接入、`scene::state` 持有 owning
anchor，以及 prepared frame state 的帧边界发布，都属于 render-core 侧工作；不要
计入 resource 的剩余阻塞项。

## 历史实施记录
> 2026-12-29 实施进展：bindless anchor 竖切片已落地：新增 `detail::slot`/
> `detail::slot_table`、`anchor_handle`、`anchor_status`、独立 `snapshot`，以及
> manager 的 anchor 创建、`adopt`/`publish`/`query`/`pin`/`reap_pending`。
> manager 持有唯一的新 slot table（legacy `asset_slot_set` 在迁移期保留）。resource
> 默认 CTest **120/120**（119 个运行时用例 + 1 个编译失败用例）、core-only
> **99/99**，render-core 默认 CTest **127/127** 通过；URI terminal slot、prefetch_set、
> producer `shared_owner`、消费侧 anchor_set 和 render-core 资源收敛尚未开始。
>
> 2026-12-29 第二阶段：新增 `manager::request_anchor(uri)`（只接受 committed
> terminal recipe），URI terminal slot 在 commit 时建立且只把 terminal 输出写入新
> table；`prefetch_set` 和 `anchor_set` 已落地。resource 默认 CTest **123/123**
> （122 个运行时用例 + 1 个编译失败用例）、core-only **102/102**，render-core 默认
> CTest **127/127** 通过。旧的 `asset_data` path 仍会发布 intermediate，消费侧和
> producer 迁移尚未完成。
>
> 2026-12-29 第三阶段：producer 边界已迁移到
> `producer_input{name, kind, shared_owner}` 和
> `task<shared_ptr<const shared_owner>>`；load executor 负责把 owner 包装回迁移期的
> legacy `asset_data`（manager commit 对相同 owner 复用旧 asset_data 指针），新的
> terminal slot 发布直接使用 owner。render-core 的 PSO/SRB/texture/buffer/mesh
> producer 与测试均已迁移；`srb_template_binding`、`srb_instance`、compute binding
> 等旧值类型仍通过 type-erased owner bridge 保留 `asset_data` 引用。resource 默认
> 123/123、core-only 102/102、render-core 默认 127/127、GPU 非窗口 125/125、
> smoke 2/2 均通过。
>
> 2026-12-29 第四阶段：render-core 的 V0 scene mesh cache 已从 `asset_set` 迁移到
> `anchor_set` + 独立 `snapshot`：通过 `manager::request_anchor(uri)` 建立 owning
> anchor，帧边界 `replace()`/`pin()`，并用 `snapshot::resolve<mesh_data>()` 取版本；
> 尚未提交 terminal recipe 的绑定保持未锚定并在后续帧重试。resource 默认
> 123/123、core-only 102/102、render-core 默认 127/127、GPU 非窗口 125/125、
> smoke 2/2 均通过。公开 `asset_set` 仍保留给迁移期 resource 内部/测试，prepared
> frame state 与 snapshot 复用尚未实现。
>
> 2026-12-29 第五阶段：公开 `asset_set`/`asset_set::snapshot` 已退役并删除；
> intermediate 输出不再发布到 legacy asset_data 表，legacy acquire 只接受 terminal
> target；terminal/intermediate role 变更实现了 live-anchor 拒绝降级、无 owner 时
> 回收 URI slot、升级时重建 terminal slot；render-core 的 `resource/legacy/`
> 目录已删除；Diligent 资源实现、SRB binding、命令列表、GPU task lane、fence、
> format mapping 和 texture 创建已从 `device_impl.cpp` 拆分到独立文件。resource
> 默认 123/123、core-only 102/102、render-core 默认 127/127、GPU 非窗口
> 125/125、smoke 2/2 均通过。prepared frame state、legacy asset-data reaping 和
> snapshot 复用仍待实现。
>
> 2026-12-29 第六阶段：`asset_lease` 已删除，legacy slot 的 `use_count` 和 URI
> anchor 的 `asset_lease` guard 一并移除；`manager::acquire` 改为只触发加载、
> 不登记 demand，`request_anchor` 直接触发 legacy 加载；`manager::asset_use_count`
> 现在读取 URI slot 的 anchor owner 数。resource 默认 121/121、core-only 100/100、
> render-core 默认 127/127 通过。`reap_pending` 的生产调用点只剩
> `manager::pin()`（`anchor_set::pin()` 与 runtime scene mesh cache 每帧路径），
> 其余调用都来自测试或公开维护入口 `manager::reap_pending()`。
>
> 2026-12-29 命名调整：CPU payload 不再使用 `_asset` 后缀：`cpu_buffer_asset` 改为
> `cpu_buffer`，工厂 `make_cpu_buffer_asset` 改为 `make_cpu_buffer`；render-core 的
> CPU mesh payload `mesh_asset` 改为 `mesh_data`，内部 `mesh_asset_builder` 改为
> `mesh_data_builder`。resource 默认 121/121、core-only 100/100，render-core 默认
> 127/127、GPU 非窗口 125/125、window smoke 2/2 均通过。
>
> 2026-12-29 kind 拆分：在 `binary` 之后追加
> `graphics_pipeline` 与 `compute_pipeline`；当时 `pso` 仍保留为 legacy graphics
> pipeline kind，SRB producer 也仍接受 legacy `kind::pso`。现有 producer 与测试随后
> 迁移到 `kind::graphics_pipeline`，`compute_pipeline` 的 manager producer 随后已在
> render-core 接入（见 render-core 的 next-todo）。
> resource 默认 122/122、core-only 101/101，render-core 默认 128/128、GPU 非窗口
> 126/126、window smoke 2/2 均通过。
>
> 2026-12-29 kind 清理：删除 `kind::pso`（值 1 不复用）；`kind::srb` 在值 2 上改名为
> `kind::shader_binding_layout`；render-core 的 `srb_producer` id 改为
> `render.shader_binding_layout`。resource 默认 122/122、core-only 101/101，render-core
> 默认 132/132、GPU 非窗口 130/130、window smoke 2/2 均通过。
>
> 2026-12-29 kind 数值压缩：移除 value 1 的保留间隙；`shader_binding_layout`
> 从 2 改为 1，`texture` 及后续枚举依序前移。旧名称 `pso` 仍不被接受；resource
> 默认 111/111、core-only 89/89，render-core 默认 132/132、GPU 非窗口 130/130、
> window smoke 2/2 均通过。
>
> 2026-12-29 future anchor：`request_anchor(uri)` 放宽为接受任意合法 URI；未知或
> intermediate URI 先得到 unbound 稳定 anchor，不触发 load，后续 terminal commit
> 直接发布到已有 slot。`manager::load`/集合 `load()` 只对当前 terminal 成员提交
> 加载，未知/intermediate 成员保持 pending。resource 默认 111/111、core-only
> 89/89，render-core 默认 132/132、GPU 非窗口 130/130、window smoke 2/2 均通过。
>
> 2026-12-29 显式加载：`request_anchor` 改为纯绑定，不再自动加载；新增
> `manager::spawn_load(uri)`/`spawn_load(span<uri>)` 显式提交 load-only request
> 并返回 `load_handle_type`。已有 URI slot 会记录请求 observer；成功发布/回收
> 清理旧的 terminal load observer。resource 默认 112/112、core-only 90/90，
> render-core 默认 132/132、GPU 非窗口 130/130、window smoke 2/2 均通过。
>
> 2026-12-29 anchor API 合并：`slot_table` 与 manager 的
> 无 URI/URI anchor 创建入口统一为
> `make_anchor()`/`make_anchor(uri)`，均返回 `anchor_handle`；无效 URI 在
> `make_anchor(uri)` 中抛 `std::invalid_argument`。历史记录中的旧名称对应这两个
> 重载。
>
> 2026-12-30 slot 与加载解耦：`slot` 删除 state/error/load handle，只保存身份、
> owner、当前版本和释放状态；`slot_table` 删除全部 load observer API。manager
> `loading()`/集合 `loading()` 返回只提供 `statistics()` 的 `loading_handle`
> （total/ready/missing），bindless anchor 参与统计；`load()` 返回
> `load_handle_type`，不再返回聚合统计。`anchor_status` 简化为
> invalid/unbound/ready。resource 默认 113/113、core-only 91/91，render-core
> 默认 132/132、GPU 非窗口 130/130、window smoke 2/2 均通过。
>
> 2026-12-30 统计接口收敛：删除 `loading_handle` 类型及其文件，保留独立的
> `anchor_statistics`。新增 `manager::stats(anchors)` 直接返回值快照，集合提供
> `stats()`；删除 manager/集合的 `loading()` 与 `load()`，加载只保留显式
> `spawn_load(uri/span)`。scene mesh cache 对无当前版本的 anchor 显式调用
> `spawn_load()`。resource 默认 113/113、core-only 91/91，render-core 默认
> 132/132、GPU 非窗口 130/130、window smoke 2/2 均通过。
>
> 2026-12-30 slot table 命名统一：anchor adopt 与 URI 发布方法统一为
> `adopt`/`publish` 重载。manager 私有的 adopt/publish 转发与 coordinator 的
> URI 发布路径同步迁移。
>
> 2026-12-30 binding 命名统一：`slot_binding_kind` 使用 `uri`/`bindless`
> 两种模式。`bindless` 表示 slot 没有 URI 绑定，与 GPU bindless descriptor
> 无关；代码注释、测试名和文档术语统一使用 bindless。
>
> 2026-12-30 小头文件合并：`load_handle_type.hpp`、`uno.hpp`、`version.hpp`
> 合并为 `types.hpp`；`uno`/`no_uno`、`generation_type`/`revision_type` 和
> `load_handle_type` 保持原名，所有包含点及 CMake 公共头列表同步更新。
>
> 2026-12-30 scheduler 生命周期边界：runtime 的共享 scope 状态串行化并发
> `join()`，`scheduler::close()` 可在 manager 析构时排空同一 scope；manager
> 可在 scheduler 关闭后继续存在并析构。新增独立进程 lifecycle 测试覆盖并发竞争，
> runtime 同步覆盖 task_scope 析构与 scheduler close 的竞争。resource 默认
> 114/114、core-only 92/92、runtime 262/262，render-core 默认 132/132、
> GPU 非窗口 130/130、window smoke 2/2 均通过。
>
> 2026-12-29 asset_data 退役：`asset_data`/`make_asset_data`/`create_kind` 与
> legacy `asset_slot`/`asset_slot_set` 删除；manager 只保留一张 owner-only
> slot table。load plan/result/executor 与 render-core SRB/compute/texture 绑定
> 全部改用 `shared_owner`。公开 `acquire`、generic/range get、
> `compute_updates`、`asset_count`、`asset_contains`、`asset_generation` 已退休；
> typed `get<T>` 保留，`asset_use_count` 改名为 `use_count`。新增
> `loading_handle` 以及 `anchor_set`/`prefetch_set` 的 `loading()`/`load()`，提供
> 加载进度、完成与失败观察。resource 默认 111/111、core-only 89/89，render-core
> 默认 132/132、GPU 非窗口 130/130、window smoke 2/2 均通过。
>
> 2026-12-29：新增 §13「scene::state 资源引用需求」。scene::state 重构需要加载前
> 固定的 owning anchor handle、线程安全状态查询，以及与帧快照兼容的解析接口；
> §13 的优先级高于 TODO2/TODO3/TODO5 的内部整理，TODO4 的 handle 生命周期问题
> 并入 §13 一起设计。
>
> 2026-12-29 后续对齐：anchor/版本机制的设计已写入
> [anchor-design.md](anchor-design.md)。已确认新类型名为 `anchor_handle`（非模板、
> owning），owning handle 本身是硬性 demand；prefetch 只由托管 URI 容器表达，不是
> anchor API；托管资源和 bindless 资源共用 slot 的版本发布与 snapshot 解析。
> §13.3 的开放问题按该设计收敛，实施清单见 §13.7。
>
> 2026-12-29 后续收敛：anchor 与 shared_handle 的关系由 `detail::slot` 保存（slot
> 的 binding 区分 URI/recipe 与 bindless），`anchor_handle` 强引用 slot；
> `shared_handle` 不携带来源。producer 之间传递 `shared_owner`（输入仍带 recipe 的
> kind），只有 terminal recipe 的输出在 commit 时写入 slot；intermediate 输出仅
> 在 load plan 中流转。细节和影响见 [anchor-design.md](anchor-design.md) §2、§4、§6。
>
> 2026-12-29 消费侧设计：snapshot 是 manager/slot table 提供的一等不可变类型，不从
> asset_set 派生；新的强 demand 容器暂称 `anchor_set`，不持有 asset_data；prefetch
> 使用独立的托管 URI 容器 `prefetch_set`，内部为每个 URI 持有 owning anchor/demand，
> erase/destroy 即取消；它不产生 snapshot。详见
> [resource-set-design.md](resource-set-design.md)，实施清单见 §14。
>
> 范围：资源引用、共享所有权与类型擦除；`asset_data` 对 `asset_data_impl_type<K>`
> 的替换；`shared_handle<T>` / `view<T>`；Diligent 资源的包装与原生访问。
>
> 本文是这次重构的总入口。资产模型、manager、load 等模块的既有待办仍分别位于
> [asset-todo.md](asset-todo.md)、[manager-todo.md](manager-todo.md)、
> [load-todo.md](load-todo.md)；本次不合并它们。

## 1. 目标与边界

目标：

1. 在 `resource` 库中引入一个 backend-neutral 的 type-erased 资源核心
   `shared_owner`。它保存一个共享所有者和一个不依赖 RTTI 的类型 token。
2. 让 `asset_data` 和 `shared_handle<T>` 复用同一个 `shared_owner`，不再各自实现
   类型擦除和共享持有。
3. 用按 C++ 类型选择的 `make_asset_data<T>()` / `asset_data::cast<T>()` 取代
   `asset_data_impl_type<K>` 的 kind→type 注册机制。
4. 在下游统一使用 `shared_handle<T>`（拥有、可跨帧保存）和
   `view<T>`（借用、只在当前帧或当前 record 有效），使消费者不需要知道资源
   来自 resource manager 还是由 runtime/pipeline/后端直接创建。
5. 在 `render-core` 的 `resource` 层提供 Diligent 的具体实现、`resource` 构造工厂和
   opt-in accessor；`resource` 库不依赖 Diligent 或 render-core。
6. 这套核心必须同时服务 CPU 资源，例如 `cpu_buffer` 和 CPU 侧 `mesh_data`。

明确不做：

- **不把所有运行时对象塞进 `asset_data`。** `asset_data` 继续表示资源管理器发布的
  不可变资产值；`draw_state`、`render_mesh`、`srb_instance`、中间 texture/target、
  per-frame buffer 等运行时资源使用 `shared_handle<T>`，不是资产 kind。
- **不把 `shared_owner` 变成第二套资源管理器或渲染后端。** 它不解析 URI、不加载/
  解码资源、不维护 manager demand 或 generation、不创建 PSO/texture、不感知 GPU
  fence、不做调度。
- **不把 `kind` 变成运行时类型注册表。** `kind` 继续用于资产目录、URI 和 manager
  语义；C++ 对象类型由 `T` 和类型 token 表达。
- **不改变 resource manager 的发布、快照和 demand 规则。** `asset_set`、
  `asset_set::snapshot`、`asset_lease` 和 `compute_updates` 的指针身份语义保持不变。
- **不合并两套 lease。** `resource::asset_lease` 是 manager demand；render-core 的
  `frame::resource_lease` 是 submission/fence 延迟释放。
- **不把相机、`view_data` 和纯每帧值改造成资源。** 它们继续是 scene/frame value。
- **不在本次顺带删除临时资源类型。** `draw_binding`、`draw_constants`、
  `initial_scene_meshes`、内联 shader 创建路径等清理另立变更；本次只建立它们后续
  需要依赖的资源引用层。

### 1.1 分层与依赖

```text
resource 库
  asset_data                         shared_handle<T> / view<T>
  kind / create_by / manager         （消费侧引用）
        \                                /
         shared_owner
         shared owner + type token（无 RTTI）

render-core / resource
  框架 GPU 资源类型：draw_state / render_mesh / srb_instance / texture 资源 ...
  具体 backend 实现、设备创建与资源解析
  diligent/helper.hpp：包装 Diligent 对象、Diligent native accessor

render-core / frame
  view_data.camera 等帧值（不是 resource handle）
  frame::resource_lease：把 handle/shared_owner 的 owner 保活到 GPU fence 完成
```

依赖方向必须保持：

```text
render-core → resource
render-core/resource/diligent → Diligent
resource → 无 Diligent、无 render-core、无 GPU 类型
```

`resource` 库不因为新增资源核心而依赖 Diligent，`shared_owner`、`shared_handle`
和 `view` 也不包含任何 Diligent 头文件。

## 2. 当前实现与需要替换的部分

当前 `asset_data` 的形态是：

```text
asset_data:
  kind kind_
  create_kind create_by_
  std::shared_ptr<void> impl_        // 实际类型的 shared owner
```

创建和访问依赖 kind 与 C++ 类型之间的一一映射：

```cpp
template <resource::kind K>
struct asset_data_impl_type;

template <resource::kind K>
std::shared_ptr<asset_data>
make_asset_data(create_kind create_by, asset_data_impl_type_t<K> impl);

template <resource::kind K>
asset_data_impl_type_t<K>* asset_data::cast();
```

目前这个映射被 `cpu_buffer`、`pso_asset`、`srb_template`、`mesh_data`、
`texture_asset` 和 `gpu_buffer_asset` 等类型特化，`asset_data::cast<kind::K>()` 通过
比较 `kind()` 后 `static_cast` 到对应类型。该机制把三项职责绑在了一起：

1. 资产分类（`kind`、URI、管理语义）；
2. 具体 C++ 类型（当前是 kind→type 特化）；
3. 共享所有权和类型擦除（当前是 `shared_ptr<void> impl_`）。

重构要把第 2、3 项移入 `shared_owner`，让第 1 项继续由 `asset_data` 承担。

## 3. `shared_owner`：类型擦除的共享所有者

### 3.1 职责

`shared_owner` 是一份不可变的、类型擦除的资源引用记录。它回答：

- 哪个具体对象实例被共享持有；
- 这个实例的 C++ 类型是什么，以及如何在类型擦除边界后做安全的 typed access；
- 谁负责把这个实例保活。

它不回答资源从哪里来、是否由 manager 管理、如何创建、何时可以因 GPU 工作完成而释放。

### 3.2 所有者和生命周期

建议的内部控制模型：

```cpp
namespace cyberverse::resource {

class shared_owner final {
public:
  shared_owner(const shared_owner&) = delete;
  shared_owner& operator=(const shared_owner&) = delete;

  [[nodiscard]] bool valid() const noexcept;

  // 仅做类型检查和 typed access；不暴露 owner 的裸指针。
  template <typename T>
  [[nodiscard]] const T* cast() const noexcept;

  // 仅当创建时拥有可变访问权时返回非空。
  template <typename T>
  [[nodiscard]] T* mutable_cast() const noexcept;

private:
  std::shared_ptr<const void> owner_;
  void* mutable_owner_;
  const void* type_;

  // 只能由 resource 工厂构造。
};

} // namespace cyberverse::resource
```

- `owner_` 必须由具体类型构造，例如从 `std::shared_ptr<T>` 转成
  `std::shared_ptr<const void>`，保留正确的 deleter。创建时若是可变 owner，
  `shared_owner` 同时保存同一对象的可变指针；从 `shared_ptr<const T>` 创建时该指针
  为空，因此 `mutable_cast<T>()` 返回 `nullptr`，不会用 `const_cast` 绕过 const。
- `type_` 是 `T` 的类型 token；`cast<T>()` 先检查 token，再 `static_cast`，不依赖
  RTTI、`std::type_index` 或 vtable。
- `shared_owner` 构造后不再换绑 owner 和 token；并发只读安全。引用计数的复制/销毁
  遵循 `std::shared_ptr` 规则，底层 `T` 自身的线程安全仍由 `T` 的契约决定。
- 指向同一个 shared_owner 的最后一个 `shared_ptr` 释放时，具体对象才被释放。`asset_data`、
  handle 和 lease 都只是共享这个 shared_owner。

所有权来源可以是：

```text
直接创建：std::shared_ptr<T>              → shared_owner → shared_handle<T>
资产发布：asset_data 内部的 T 共享所有者   → 同一个 shared_owner
```

下游只看到 shared_owner/handle/view，因此来源不影响消费方式。

### 3.3 类型 token

- token 由编译期模板按 `T` 生成，进程内唯一，不使用 RTTI；实现中由
  `detail::shared_owner_type_token<T>()` 返回一个函数局部静态对象的地址。
- token 只表达具体 C++ 类型，不包含 `kind`、URI、`create_kind` 或版本号。
- token 是进程/构建内的标识，不可序列化、持久化或写入资产文件。跨 DSO/插件的
  token 身份需要额外的 ABI 约束（见 §9）。
- `shared_owner` 的公开 API 不提供任意 `void*` 或任意 token 构造入口。外部只能通过
  类型化工厂包装已有的共享所有者。
- constness 由 `T` 的 const 限定和 handle/view 的构造规则表达；不允许把
  `shared_handle<const T>` 隐式转换为 `shared_handle<T>`。

### 3.4 建议接口

```cpp
// 从已经创建好的共享所有者建立 shared_owner；T 可以是 CPU 或 GPU 框架类型。
template <typename T>
[[nodiscard]] std::shared_ptr<const shared_owner>
make_shared_owner(std::shared_ptr<T> owner);
```

`make_shared_owner` 现在已在 `shared_owner.hpp` 实现，供 `asset_data`、`shared_handle`
和后续 lease 路径使用；不把“创建 PSO/texture/buffer”的函数放进这个通用工厂。

## 4. `shared_handle<T>` 与 `view<T>`

### 4.1 `T` 的取值

`T` 是框架资源对象类型，不是 Diligent 原始接口：

```text
shared_handle<const draw_state>       immutable GPU pipeline resource
shared_handle<const render_mesh>      GPU mesh resource
shared_handle<srb_instance>           lane-owned mutable SRB instance
shared_handle<const texture_asset>    manager 发布的不可变资产值
shared_handle<const cpu_buffer> CPU 资源值
shared_handle<const pso_asset>        manager 的 PSO 内容资产
```

`pso_asset` 与 `draw_state` 是不同层的对象：前者是 manager 的 `kind::pso` 内容资产，
后者是运行时 GPU pipeline 资源。`kind::pso` 对应的是 `pso_asset`，**不是**
`draw_state`。若上层资源解析需要把 `pso_asset` 中的 pipeline 暴露给绘制路径，应从
`pso_asset` 已持有的 `shared_ptr<const draw_state>` 建立一个独立的
`shared_handle<const draw_state>`；两个 handle 各自持有同一份共享实例，不能对
`kind::pso` 的 asset 直接 `cast<draw_state>()`。

`srb_instance`、中间 target、transient texture/buffer 等没有 URI/recipe 的资源直接
创建并使用 handle；`shared_handle<T>` 不要求 T 有 `resource::kind`。

### 4.2 接口草案

```cpp
namespace cyberverse::resource {

template <typename T>
class shared_handle final {
public:
  shared_handle() noexcept = default;
  shared_handle(const shared_handle&) noexcept = default;
  shared_handle(shared_handle&&) noexcept = default;
  shared_handle& operator=(const shared_handle&) noexcept = default;
  shared_handle& operator=(shared_handle&&) noexcept = default;
  explicit shared_handle(std::shared_ptr<const shared_owner> owner) noexcept;

  [[nodiscard]] explicit operator bool() const noexcept;
  [[nodiscard]] T* get() const noexcept;
  [[nodiscard]] T& operator*() const noexcept;
  [[nodiscard]] T* operator->() const noexcept;
  [[nodiscard]] view<T> view() const noexcept;

  // 供 lease 等内部路径保活；下游通常只使用共享访问。
  [[nodiscard]] std::shared_ptr<const shared_owner> owner() const noexcept;
};

template <typename T>
class view final {
public:
  view() noexcept = default;
  // 复制/移动；只从 shared_handle<T>::view() 或兼容 view 转换建立。
  [[nodiscard]] T* get() const noexcept;
  [[nodiscard]] explicit operator bool() const noexcept;
};

} // namespace cyberverse::resource
```

- `shared_handle<T>` 是 owning、可拷贝、可移动、可空的；拷贝只增加 shared_owner
  的引用计数。`get()`/`operator->()` 返回的指针是借用，持有 handle 期间有效。
- `shared_handle<T>` 可以由 `std::shared_ptr<T>` 直接构造，也可以由已有
  `shared_owner` 显式构造。后一种路径会验证 token；非 const `T` 需要创建该
  shared_owner 时具有可变访问权，否则得到空 handle。const 到 mutable 的转换不会
  被隐式接受。
- `view<T>` 是非 owning、可拷贝的借用，只保存 typed 指针；不得用它延长
  生命周期，也不得从它构造 owning handle。
- view 只能从 handle 取得或经 cv-compatible 转换得到；帧资源表/编译器必须先持有根
  handle，再由它建立 view。不要把 frame 数据中的临时指针保存到下一帧。
- 持久状态应持有 handle；`draw_packet` 等只在一个 record 内消费的字段可以使用 view。
  无论消费侧用 view 还是 handle，根 owner 必须由 pipeline、frame 资源表、asset 快照
  或 `frame::resource_lease` 持有。
- 不提供从任意裸 `T*` 的公开 owning 构造；handle 必须从共享所有者或已有 handle
  构造。由可信的 frame/资源表内部建立 view 时也不能越过根 owner 的生命周期。
- `shared_handle` 不携带 `resource::kind`。类型安全由 `T` 保证；若动态边界需要
  kind，继续使用 `asset_data.kind()`，不要让 handle 变成资产分类对象。

### 4.3 构造规则

建议提供：

```cpp
template <typename T>
[[nodiscard]] shared_handle<T>
make_shared_handle(std::shared_ptr<T> owner);
```

并支持：

```text
shared_handle<T>        → shared_handle<const T>   允许收紧 const
shared_handle<const T>  → shared_handle<T>         必须编译失败
```

从已有 shared_owner 创建 handle 时，必须验证 token；token 不匹配返回空 handle。只有
创建 owner 时具有可变访问权，非 const handle 才非空；只读 owner 会得到空 handle。
`const`/mutable 转换由工厂和类型系统约束，不能在消费侧通过一次无检查的
`const_cast` 绕过。

## 5. `asset_data` 改造

### 5.1 新形态

```text
asset_data:
  resource::kind kind_
  create_kind create_by_
  std::shared_ptr<const shared_owner> owner_
```

`asset_data` 仍然 final、不可拷贝/移动、只能通过 `std::shared_ptr` 拥有；它仍然不保存
revision、generation 或内容身份。shared_owner 替换原来的 `shared_ptr<void> impl_`。

### 5.2 工厂与访问

目标接口方向：

```cpp
template <typename T>
[[nodiscard]] std::shared_ptr<asset_data>
make_asset_data(resource::kind type, create_kind create_by, T value);

template <typename T>
[[nodiscard]] std::shared_ptr<asset_data>
make_asset_data(resource::kind type, create_kind create_by, const shared_handle<T>& value);

template <typename T>
[[nodiscard]] const T* asset_data::cast() const noexcept;

template <typename T>
[[nodiscard]] T* asset_data::cast() noexcept;  // 仅底层 owner 可变时非空
```

- 移除 `asset_data_impl_type<K>`、`asset_data_impl_type_t<K>` 及其所有 CPU/GPU
  特化。
- `asset_data::cast<T>()` 只检查 shared_owner 的类型 token；类型不匹配（含 kind 相同但 T
  不同）返回 `nullptr`。它不再通过 kind 决定类型。
- 新值仍由生产者提供具体 T。`kind` 和 token 的分类一致性由 producer/manager 的
  加载与发布路径保证；不再在 `resource` 库核心维护 kind→type 的静态映射。
- `kind` 与 `T` 不一致时不会由 `resource` 核心报错：`kind` 是生产者选择并随资产
  发布的目录信息，类型安全仍由 token 保证。可选的 `resource_kind<T>`/kind 校验
  trait 只能用于 producer 的编译期或调试检查，不得恢复核心的 kind 分派。
- `asset_data` 的 `kind()` 和 `create_by()` API 保留；`compute_updates` 仍按
  `std::shared_ptr<asset_data>` 指针身份判断发布变化，不改为比较 shared_owner 或内容。
- 生产侧既可以从一个已有 `shared_handle<T>` 发布 asset，也可以在当前
  `make_asset_data<T>(kind, create_by, T)` 路径中把值移入共享存储后再建立 shared_owner。
  两条路径都使 asset_data 和 handle 共享同一个类型化实例。

### 5.3 与 manager 的边界

`asset_data` 的 shared_owner 只拥有具体资源实例，不拥有 manager、slot 或 demand：

```text
asset_set / snapshot  ──持有──> std::shared_ptr<asset_data>
                                   └─ shared_owner ─> T 实例
shared_handle<T>    ──持有──> shared_owner ─> T 实例
```

- snapshot 仍负责“同一 URI 表版本”的一致性；handle 固定的是某一个具体实例版本，
  不查询 manager，也不随 reload 自动切换。
- handle 可以比 asset_data 包装对象活得更久；它保活所指向的 T，但不能凭此声称继续
  持有 manager 的 demand。需要 manager demand 的调用方继续持有 asset_set/asset_lease。
- resource manager 将来实现零需求 reaping 时，仍按自己的 demand 策略回收 slot；已经
  发出的 handle/lease 由 shared_owner 的所有者保活。不要把这项行为与 asset 回收策略混为
  一谈。

## 6. Diligent 实现与原生访问

### 6.1 位置与分层

新增：

```text
render-core/src/cyberverse/render_core/resource/
  diligent/
    helper.hpp
    helper.cpp
```

这些实现放在 `render_core/resource` 下，不属于 `resource` 库。Diligent 类型只在
render-core 的 opt-in 头文件和实现中出现。现有
`recording/diligent/helper.hpp` 继续负责 record 阶段的 device/context 访问；新的
`resource/diligent/helper.hpp` 负责资源包装和原生资源访问，两者不要合并。

### 6.2 helper 的职责

建议在 `cyberverse::render::resource::diligent` 命名空间提供三类能力：

1. **从 Diligent 资源创建/包装框架资源**：
   - backend 使用 Diligent 创建函数产生 `Diligent::RefCntAutoPtr<...>` 后，把它和必要
     的描述符、view 一起移入框架资源对象 `T`；
   - 由该 T 的共享所有者创建 `shared_owner` / `shared_handle<T>`；
   - 从已存在的 Diligent 对象包装时，必须建立可正确释放的 RAII 所有权，不能把
     borrowed native pointer 误当成 owning handle。
2. **框架资源的类型化原生访问**：

   ```cpp
   template <typename T>
   struct native_access;

   template <>
   struct native_access<draw_state> {
     using native_type = Diligent::IPipelineState;
     [[nodiscard]] static native_type* get(const draw_state& state) noexcept;
   };
   ```

   每个特化按 T 返回实际原生对象（PSO、buffer、texture、view 等）。声明和实现只出现在
   这个 opt-in 层；通用 shared_owner、handle、asset_data 不提供 raw Diligent 接口。
3. **Diligent 特有的创建工厂**：
   - 例如从 device + 描述符创建 `draw_state`、`render_mesh`、`srb_instance`、
     texture/buffer 框架资源并返回 `shared_handle<T>`；
   - 工厂仍需调用具体 device/resource backend 和上传路径，不能绕过它们直接在
     shared_owner 中创建原生对象；
   - 若对象要成为 manager 资产，由 producer 使用已经创建的 T 构造 `asset_data<T>`，
     helper 不负责 URI、demand 或 reload。

### 6.3 原生访问的约束

- `native_access<T>::get()` 返回的 Diligent 指针是 **borrowed native pointer**；
  调用方必须同时持有产生它的 handle/shared_owner、asset 快照或 frame owner。native pointer
  不拥有资源，也不延长生命周期。
- 访问器只通过 T 的 backend 私有访问拿到原生对象，不能靠 `reinterpret_cast` 探类型；
  token 检查发生在 handle/shared_owner 层，原生层不需要 RTTI。
- native accessor 不返回可以重新绑定资源的接口。若高级代码直接修改原生对象，必须由
  该 T 的线程/同步契约和调用方负责；不能绕过资源版本的不可变约束后仍要求 manager
  认为值未变。
- 原生对象的释放仍由 T 的 backend owner 完成；handle 只负责 T 的共享生命周期。
- 通用 shared_owner 不提供“执行任意 Diligent 操作”的虚接口，也不定义第二套 device seam。

### 6.4 CPU 资源

`cpu_buffer` 等 CPU 资源直接使用 `shared_owner`、`shared_handle<T>` 和
`view<T>`，只需要 `resource` 库；不能为了使用这套模型而引入 Diligent、
device 或 render-core。CPU 资源的拥有者就是一个普通 `std::shared_ptr<T>`；其
`shared_owner` 持有的 owner 和 GPU 资源语义相同，只是 T 没有 backend 实现。

## 7. `frame::resource_lease` 与 fence

`resource_lease` 的语义不变，仍然是每个 submission 的**延迟释放 owner 集合**：

```text
record:
    context.resources.retain(handle)
submit:
    render_inflight_submission {
        record.resources
        fence completion
    }
reap:
    completion.is_complete() == true
        → erase in-flight
        → resource_lease 析构
        → handle/shared_owner 的 owner 释放
```

需要增加的是统一的 handle 入口：

```cpp
template <typename T>
void retain(const resource::shared_handle<T>& handle);
```

- lease 内部可以保存 handle 的 shared_owner（或等价的 type-erased owner）；不关心 T，也不
  接触 Diligent。
- `view<T>` 不能单独交给 lease 保活。使用 view 的调用链必须另外持有根
  handle/owner，否则 lease 无法知道该保活谁。
- `resource_lease` 自己不等待 fence，也不查询 completion。`render_inflight_submission`
  和 runtime 的 `reap_completed_submissions()` 决定何时析构 lease。
- `shutdown()` 仍先走 `device_->wait_idle()`，再清空 in-flight。
- 继续保留 `resource_lease` 在 render-core。通用资源库没有 command list、submission
  或 GPU fence 语义；`resource::asset_lease` 也继续单独管理 manager demand。
- 既有 `retain(std::shared_ptr<T>)` 可在迁移期保留给低层/既有调用点；新代码优先
  retain handle。迁移完成后评估是否把它收缩为 detail-only，不能在公共路径重新引入
  “调用方手工管理裸 owner”的常态。

## 8. 非资源：相机和每帧值

相机、view、target description 不进入 `shared_owner`：

```text
scene::state 中的 camera entity + transform
    → view preparation
    → frame::view_data.camera（矩阵、投影、裁剪等只读值）
    → recorder 当前 record 内读取
```

- 相机所有权属于 scene/runtime，生命周期由 scene/frame/record 限定。
- `view_data` 和 camera 是帧值，不是共享 GPU 资源；不需要 `shared_handle`、类型
  token、manager demand 或 fence 保活。
- 外部提供的相机应转换为 per-frame view input/value，不包装为 manager asset。
- 纯配置（例如 pipeline 的 settings、常量参数）继续是 compiler/recorder 的值或
  不可变共享配置，不能因为需要共享就都塞进资源核心。
- 后续如果要替换 `frame::target_binding` 的 `const void*`，应使用 render-core 的
  typed target handle；这和本次的通用资源引用层相关但不是同一个类型，不要复用
  `shared_handle<T>` 去掩盖 target 的帧/后端语义。

## 9. 实施顺序与待办

### R1 建立通用 shared_owner 与 handle/view

- [x] 在 `resource/src/cyberverse/resource/` 增加 `shared_owner.hpp`、
  `shared_handle.hpp`、`view.hpp`；同步 CMake `HEADER_FILES`、umbrella
  和文档。
- [x] 实现无 RTTI 类型 token、typed cast、共享 owner 转移、空 handle、拷贝/移动、
  `handle<T> → handle<const T>` 转换；禁止 const→mutable、view→owning。
- [x] 添加只使用 CPU 对象的单测：owner 生命周期、token 不匹配、空值、拷贝身份、
  const 规则、shared_owner 释放/共享、view 不保活。用 `-fno-rtti` 编译探针验证。
- [x] 不改变现有 `asset_data` 行为；先让这两个抽象独立成立。

### R2 将 `asset_data` 改为持有 shared_owner 并移除 kind→type 映射

- [x] `asset_data` 内部持有 `std::shared_ptr<const shared_owner>`；保留
  `kind`、`create_by`、不可拷贝/移动和 `shared_ptr<asset_data>` 身份语义。
- [x] 将 `make_asset_data<K>` / `asset_data::cast<K>()` 替换为按 T 的工厂与
  `asset_data::cast<T>()`；删除 `asset_data_impl_type` 全部特化及文档/测试中的引用。
- 本次没有新增 kind/T 一致性 trait；`kind` 与具体 T 由 producer 选择，类型安全由
  shared_owner 的 token 保证，不改变 manager 的发布规则。
- [x] 更新 resource 模块的 CPU asset、producer 示例、冻结的 `rtti_free_compile.cpp`、
  模型/流程/加载测试；验证旧 `shared_ptr<asset_data>` 身份 diff、snapshot 和 lease
  行为不变。

### R3 迁移 render-core 的 CPU/GPU 资产

- [x] `cpu_buffer` 与 CPU 侧 `mesh_data` 优先验证无 Diligent 的通用路径。
- [x] 迁移 `pso_asset`、`srb_template`、`mesh_data`、`texture_asset`、
  `gpu_buffer_asset` 及其 producer：显式选择 T 与 kind，不再依赖 kind→type 特化。
- [x] 更新 `detail/device_impl.cpp` 等消费点到 `cast<T>()`；不把
  `draw_state`、`render_mesh`、`srb_instance` 强行变成新的 asset kind。
- [x] 确认 manager 的 URI/snapshot/generation 观测量与测试断言未改变；GPU 资源仍由
  原有 device/upload 路径创建。

### R4 增加 Diligent helper 与原生访问（render-core）

- [ ] 新增 `render_core/resource/diligent/helper.hpp/.cpp`；声明按 T 特化的
  `native_access<T>`，在实现文件中通过现有 backend owner 获取原生对象。
- [ ] 提供从框架资源共享所有者建立 handle 的包装路径，以及针对已有 GPU 框架类型
  的创建工厂；禁止 `shared_handle<Diligent::...>`。
- [ ] 不把 raw native pointer 变成 owning 对象；对每个 accessor 记录其前置 owner、
  线程和 device 约束。
- [ ] 新增非窗口 GPU 测试：真实创建的资源经 handle 包装后 `native_access` 返回同一
  原生实例；handle/asset 共享所有者；资源在 handle 释放前不提前销毁。

### R5 统一延迟释放与消费侧（render-core）

- [x] `frame::resource_lease` 增加 `retain(shared_handle<T>)`，其内部保存 handle 的 shared_owner/owner；
  现有 submission/fence 回收路径语义不变。
- [x] `draw_packet` 的 state/mesh/binding 使用 `view`，runtime/recorder 以
  `shared_handle` 持有 draw_state/mesh/binding 根，并通过资源 lease 保活到 fence；
  draw scope 的 target 仍按帧值处理。
- [x] render-core 主渲染 scene mesh 消费接入：runtime 持有 runtime 级 `asset_set`，
  每帧 `update()`/`pin()` 后用 typed `snapshot.get<mesh_data>()` 读取已发布版本，
  按 shared owner 身份派生 `render_mesh`，由 draw packet `view` 借用、in-flight
  `resource_lease` 保活；`initial_scene_meshes` 直连配置已删除。
- [ ] material/SRB 等后续消费者接入共享 handle；不在本项改写 draw_binding 创建路径。
- [x] 更新测试：view 不保活、lease 在 completion 完成前保活、完成后释放、shutdown
  等待 device idle。

### R6 文档与验收

- [x] 更新 [asset-design.md](asset-design.md)、[asset-module.md](asset-module.md)、
  [overall-design.md](overall-design.md) 和 `AGENTS.md` 中关于
  `asset_data_impl_type`、构造工厂、所有权与 accessor 的契约。
- [x] 记录 `shared_owner`/handle/view 的文件、命名空间、创建入口和生命周期规则；
  resource 文档已覆盖 CPU 路径，Diligent 原生访问示例归 render-core 文档。
- [x] 保持默认 CTest 与 opt-in GPU 非窗口测试通过；必要时更新测试计数。
- [ ] （render-core）完成后再单独立项清理 §1 列出的 V0 临时类型，不要把它们和
  本次重构混为一次 API 变更。

## 10. 验收标准

### 功能

- CPU 与 GPU 框架资源都可以用同一个 `shared_owner` 表示；CPU 路径不需要
  Diligent。
- `asset_data` 和 `shared_handle<T>` 可以共享同一个 shared_owner；handle 可以比
  `asset_data` 包装对象活得更久，并仍访问到同一具体实例。
- 从 manager 资产取到的 handle 不改变 `asset_set`/snapshot 的版本一致性，也不让
  handle 自动成为 manager demand 或自动追踪 reload。
- 类型不匹配的 cast 在运行时返回空/失败，不能把 A 类型当作 B 类型读取。
- `frame::resource_lease` 仍只在 completion 完成后释放 owner，CPU/GPU owner 的行为
  一致。
- Diligent 原生指针只能通过 opt-in accessor 获得；accessor 不延长生命周期，
  `resource` 库不存在 Diligent 依赖。

### 编译与依赖

- `resource` 目标在无 Diligent、无 render-core 的情况下编译和测试。
- `-fno-rtti` 探针通过；类型检查不依赖 RTTI。
- 公共 `shared_handle<T>` 不接受 `Diligent::I...*` 作为 T。
- 禁止 const handle→mutable handle、view→owning handle 的隐式路径。

### 测试补充

- shared_owner 所持 owner 的最后一个 handle/asset/lease 释放时机；多个 handle 共享
  同一实例的引用计数。
- `asset_data::cast<T>()` 在 kind 相同但 T 不同时失败；旧 kind→type 特化完全移除。
- manager：acquire、snapshot pin、更新/reload、lease 释放与 handle 存活交错。
- Diligent：真实资源创建、包装、原生 pointer 一致、GPU fence 前后保活。
- 回归：默认 CTest、opt-in GPU 非窗口；若触及窗口资源初始化，再补 window smoke。

## 11. 已定事项与剩余约束

| # | 决策 | 当前结论 |
| --- | --- | --- |
| 1 | `shared_owner` 是否作为公开低层类型 | 已作为 `resource` 的公开 type-erased 基础设施；它仍不是普通消费入口，构造只能经 `make_shared_owner`。 |
| 2 | `shared_handle::owner()` 是否公开 | 已保留只读共享访问，供 lease 和 asset 共享使用；下游优先使用 handle/view。 |
| 3 | mutable handle 的入口 | 已实现：直接从 mutable owner 构造；从只读 owner 构造非 const handle 得到空 handle。`asset_data` 的 const cast 始终可用，mutable cast 仅对具有可变访问权的 owner 非空。 |
| 4 | kind 与 T 的一致性校验 | 当前由 producer/manager 选择并保证；没有 `resource_kind<T>` 校验，也没有 kind→type 分派。 |
| 5 | 类型 token 的跨 DSO 稳定性 | 仍未解决：V0 以同一进程镜像中的 token 地址为准，不可序列化。若资源句柄进入插件边界，需要单独的共享 ABI token 注册设计。 |

## 12. 下一阶段：公开消费面收敛到 `shared_handle` / `view`

> 本轮只执行 **TODO1**。后续 resource 内部结构、需求表示和统一内部类型
> 暂不在本轮改动的范围内。
>
> 目标：普通资源使用者只依赖 `shared_handle<const T>` 和 `view<T>`；
> 资产目录、版本管理、需求和租约由 manager/runtime 在内部承担。

### 12.1 目标分层

```text
公开消费面
  shared_handle<const T>   固定一个确定版本，可跨帧、可交给 GPU 延迟释放
  view<T>                  当前帧或 record 内的借用

生产者 / 低层资源边界
  shared_owner             类型擦除的共享实例

manager / runtime 内部
  asset_record             kind、create_by、shared_owner
  asset_slot               当前发布版本、需求计数
  asset_set                获取、跟踪与更新
  asset_snapshot           某个版本集合的一致视图
  asset_lease              manager demand
```

- `asset_data` 不再是对普通消费者必要的读取类型。它更适合作为 manager 发布记录或
  producer/manager 的低层边界；待 TODO2 明确 producer 返回值后再决定是否移入
  `detail` 或更名。
- `asset_set` / `snapshot` 的版本一致性语义不能消失，但可以在 TODO3 中收进
  manager/runtime。普通消费者不需要认识这两个类型。
- `shared_owner` 是类型擦除的共享所有权记录，`shared_handle<T>` 是类型化拥有句柄，
  `view<T>` 是非拥有借用。三者不合并成同一个类型；它们的职责仍然不同。

### 12.2 版本和生命周期约束

- `shared_handle<T>` 固定一个具体版本，不会在使用者持有期间自动变成 manager 的
  新版本。旧 handle 继续保活旧资源，直到最后一个拥有者释放。
- “自动版本管理”的含义是 manager/runtime 在帧或刷新边界取得新版本、生成新 handle；
  不是修改已经发出的 handle 所指向的内容。需要 live accessor 的接口必须是另一类
  类型，不能复用 `shared_handle<T>`。
- `view<T>` 仍只借用，不延长生命周期；它不能单独交给 `frame::resource_lease`。
- TODO1 的 typed read 不注册 manager demand，也不改变
  `frame::resource_lease` 的 fence 语义；现有 `asset_set` / `asset_lease` 仍负责
  demand。
- 如果后续要隐藏 `asset_set` / `asset_lease`，anchor handle 方案已确定由 owning
  `anchor_handle` 本身承担强持有/硬性 demand，不新增独立的 keepalive guard；
  详见 [anchor-design.md](anchor-design.md) §3.2 和本文 §13.7。

### 12.3 后续 TODO

#### TODO1：消费侧按类型读取（已完成）

- [x] 为 `manager`、`asset_set` 和 `asset_set::snapshot` 增加
  `get<T>(uri) -> shared_handle<const T>`。T 是资源 payload 类型；类型匹配仍由
  `shared_owner` 的 token 检查。
- [x] URI 不存在、尚未加载或类型不匹配时返回空 handle；不抛异常、不注册 demand。
- [x] 保留现有 `get(uri) -> shared_ptr<asset_data>` 作为 manager/内部机器读取路径，
  不在本轮删除 `asset_data`。
- [x] render-core 中从 manager 读取资源的消费点改用 typed get；这些调用点不再手写
  `asset_data::cast<T>()`。本轮没有 snapshot 读取调用点。
- [x] 新增测试：typed read 的成功、缺失、类型不匹配、与旧 `get(uri)` 指向同一
  payload，以及不改变 demand。
- **本轮不做**：未修改 `producer_base` 输入/输出、`srb_template_binding`、
  `srb_instance::set_resource`、`compute_state` 或 device seam 中的 `asset_data`
  存储；未改变 `asset_set`/snapshot 的实现；未移除 `asset_data`；未引入 manager
  handle keepalive。

#### TODO2：producer 返回值与 `asset_data`

- [x] 把 producer 输出从 `asset_data` 改为 `shared_owner`；producer 输入改为
  `producer_input{name, kind, shared_owner}`，由 recipe/definition 提供 kind。
  消费侧只保留 `shared_handle`/`view`；类型擦除边界不强行使用类型化 handle。
  （2026-12-29；render-core producer 与测试已迁移）
- [x] 接受 `produced->kind()` 校验从 load executor 消失：输出 kind 由 recipe node
  的 URI/definition 确定，producer 契约保证返回内容的类型；类型不匹配在 typed
  resolve/cast 时表现为空。若将来要恢复校验，应设计 producer 输出契约检查，而不
  是恢复 `asset_data` 元数据。（load executor 现在按节点 kind 包装 owner）
- [x] `asset_data` 已整体删除，不再需要移入 `detail` 或保留内部 record；`kind`/
  `create_by` 不进入 `shared_handle`，load/result/binding 均使用 `shared_owner`。

#### TODO3：内部化需求与版本表

> 可继续推进，但必须保留帧一致性快照语义；§13 的 anchor handle 解析需要在一个
> 帧内固定内容版本。anchor handle 落地前不要删除/隐藏 snapshot 能力。

- [x] 按 [anchor-design.md](anchor-design.md) 在 manager 内建立独立的
  `detail::slot_table` 组件和不可变 snapshot；`asset_set`/`asset_lease` 已删除。
- [ ] （render-core）定义 frame/refresh 边界：runtime 何时取得快照、何时发布新
  handle、何时释放旧版本；consumer 只接收 handle/view。
- [x] 异步加载通过 `load_handle_type` 报告完成；调用方持有 anchor，完成后通过
  typed `get<T>` 或 `pin()`/`snapshot.resolve<T>()` 取值，不回调交付 `asset_data`。
- [x] 为 anchor handle 提供 per-frame `pin()`/`resolve<T>()` 接口。

#### TODO4：manager handle 的生命周期

> 已定（2026-12-29）：owning `anchor_handle` 本身就是强持有和硬性 demand；最后
> 一个 owner 释放后，资源系统才可以取消加载/回收 slot 和当前版本。GPU fence
> 仍由具体版本 handle/lease 负责。prefetch_set 内部持有 anchor/demand，但不对外
> 暴露 anchor，也不固定版本。

- [x] 实现 slot 的 owner/demand 计数、复制/移动/析构和最后 owner 语义；
  加载侧、scene、resource cache 共享同一套 anchor 计数，不再新增独立 guard 类型。
- [x] 定义当前版本替换后旧版本由 snapshot/shared_handle 保活、失败更新不替换当前
  版本，以及 slot 与 table/manager 的析构顺序；forced reload 入口仍见 §0.1。
- [x] 保证非 owning 的观察路径不延长 anchor/内容生命周期；不把预取容器当作 owner。

#### TODO5：边界收尾

- [x] 在公共 umbrella 和文档中区分 consumer API、producer/manager 低层 API 与
  render-core backend API。
- [x] 保持 `frame::resource_lease` 与 manager demand 分离；保持
  `shared_handle`/`view` 与 Diligent native pointer 分离。

## 13. scene::state 资源引用与稳定 anchor handle 需求（2026-12-29）

> 关联：[render-core scene::state 设计](../../render-core/docs/scene-state-design.md)。
>
> 背景：scene::state 目标持有 live scene 引用的资源 anchor，并允许场景引用尚未
> 加载或加载失败的资源；owning anchor 的硬性 demand 使 source/content 在场景持有
> 期间不被淘汰，GPU 驻留/分页仍由 renderer/resource 独立管理。当前 scene::state
> 重构先只移除日志/缓存，资源引用
> 仍是不透明的 `scene::resource_handle`；临时改用 `resource::shared_handle<T>` 的
> 方案已暂缓，不作为当前实现路径。
> 本节的最终目标是 resource 库提供稳定的 anchor handle，且不破坏现有
> `shared_handle<T>`、`asset_set::snapshot` 和 frame content 一致性。
>
> 优先级：本节是 scene::state 资源所有权重构的前置需求。与 §12 TODO2–5 冲突时，
> 先满足本节；`resource` 现有的 `shared_owner`、`shared_handle` 和 `view` 语义
> 仍保留，不把 anchor 混入这些类型。

### 13.1 三层职责

```text
scene::state
  └─ 持有 owning resource anchor handle
       身份、需求、生命周期；允许 unresolved/failed，owning 期间不淘汰内容

renderer / frame boundary
  └─ resolve anchor
       → shared_handle<const T>（某一具体内容版本）
       → frame snapshot / resource lease 固定本帧内容版本

resource / streaming
  └─ 持有 slot、source、加载状态和内容
       负责 I/O、CPU 资产、reload、无 owner 时回收；GPU 驻留/分页在
       renderer/resource 层
```

- anchor handle **不是** `shared_handle<T>`，也不是 `shared_owner`。
- `shared_handle<T>` 固定一个具体内容版本，可以跨帧保持旧版本。
- anchor handle 固定的是资源身份和 ownership；内容版本可以在 reload 后变化。
- 帧内一致性继续由 snapshot/lease 保证，不由 anchor handle 隐式保证。

### 13.2 稳定 anchor handle 的要求

1. **加载前可分配、身份稳定**
   - handle 可以在 I/O、解码、上传和内容存在之前分配；
   - 加载中、失败、reload 过程中 identity 不改变；内容只在没有 owner 后回收；
   - 如果 slot 会被复用，handle 必须带 generation/epoch，过期 handle 不能解析到
     新槽；
   - handle 不能只是 URI 的临时观察者；至少同时支持 URI 来源和非 URI 的 CPU mesh
     handoff/直接资产来源。
2. ** owning / 引用计数**
   - scene::state 直接保存 anchor handle，不维护额外的 scene 本地 id → anchor 表；
   - owning anchor handle 本身就是硬性 demand；live scene、resource cache、显式
     owner 都可以持有一份 owner；
   - 最后一个 owner 释放后，资源系统才可以取消加载或回收 anchor/content；
   - GPU fence 的延迟释放仍由 view/record 的 `frame::resource_lease` 管理，不能用
     anchor 引用计数替代。
3. **状态可查询**
   - 提供线程安全、非阻塞的资源可用性查询接口；逻辑侧和 renderer 都可以查询当前
     是否有版本（anchor_state/query、manager::stats()）；
   - 等待/加载中、完成、取消和失败只由加载请求的 `load_handle_type` 报告，slot 和
     anchor 不保存这些加载状态；
   - 逻辑侧查询的 ready 只是当前观察值；renderer 实际使用前必须重新确认；
   - GPU ready/upload/residency 是 renderer/resource 的独立状态，不能伪装成
     anchor 的资源可用性状态。
4. **请求和所有权语义**
   - prefetch 不是 anchor API 或独立动作；托管资源的 prefetch 由向
     `prefetch_set` 加入 URI 表达，容器内部持有 owning anchor/demand，加载完成后
     不会因零 owner 立即释放；erase/destroy 释放 demand，即取消 prefetch；
   - prefetch_set 不对外暴露 anchor，不固定版本，也不产生 snapshot；
   - scene 引用通过 owning anchor handle 触发硬性 demand；正确性不能依赖逻辑侧是否
     预测成功；
   - bindless 资源的预取由开发者自己的类实现，resource 库不提供；
   - handle 的分配/query API 必须能从逻辑侧调用，不依赖单向 frame bridge 的往返；
   - 加载失败、资源回收和卸载不能回滚 scene delta，也不能推进 scene revision。
5. **内容解析与帧一致性**
   - anchor 只能通过 snapshot 解析为固定的 `shared_handle<const T>`；只有该
     snapshot 固定了内容时才能获得非空 handle；
   - renderer 在帧边界解析本帧需要的 anchor 集合，并用 snapshot/asset lease 固定
     每条内容版本；同一帧的所有 view 使用同一批版本；
   - 帧中发生 reload/commit 不改变已取得的 snapshot；旧 `shared_handle` 继续由
     使用者/GPU lease 保活；
   - 下一帧可以解析到新版本，旧版本保持到最后一个持有者/fence 完成；
   - 如果需要显式版本 pin，必须是与 source/GPU residency 分开的显式字段，不能
     复用“ready 状态”表达。
6. **与现有实现兼容**
   - 不改变 `resource::shared_handle<T>` “固定一个具体版本”的语义；
   - 不改变 `asset_set::snapshot` 的版本一致性语义；可以在后续 TODO3 内部化实现，
     但必须为 anchor/frame resolver 保留等价能力；
   - 不把 `asset_data`、`asset_slot`、`asset_lease` 直接暴露为 scene API；
     scene::state 只持 anchor handle，T 和具体 manager/backend 留在 resource/
       render-core；
   - 类型/kind 校验可以沿用 `shared_owner` token 或 slot 的 kind 信息，
     不能让 scene::state 依赖某种具体 GPU backend 类型。

### 13.3 已确认的接口方向（2026-12-29）

详细契约见 [anchor-design.md](anchor-design.md)。下面的名称和函数归属仍是概念
接口，实现时细化；下列语义已经确定：

```cpp
// anchor/版本表或 manager 的入口
anchor_handle make_anchor();                         // bindless：先取得身份，尚无内容
anchor_handle adopt(shared_handle<const T> content);  // 直接资产/CPU/GPU handoff
void publish(anchor_handle anchor, shared_handle<const T> next_content);
anchor_handle make_anchor(uri resource);             // URI：取稳定 owning anchor；无效 URI 抛异常

anchor_state query(anchor_handle handle) const noexcept;

// 不可变 snapshot：在帧边界 pin，之后只能解析
snapshot pin(std::span<const anchor_handle> required);
shared_handle<const T> snapshot::resolve<T>(anchor_handle handle) const noexcept;
```

- `anchor_handle` 非模板、类型擦除、不可解引用；类型检查在 `resolve<T>()` 或发布
  时通过 `shared_owner` token 完成；
- anchor 直接强引用 `detail::slot`；slot 的 `current_version` 是类型擦除的
  `shared_owner`，slot 的 `binding` 区分 URI/recipe 与 bindless，关系不存在第二张
  anchor → handle 表；
- `shared_handle` 只拥有一个固定版本，不携带 URI 或 bindless 来源；需要知道来源/
  更新路径的代码持有 anchor/slot，而不是从版本 handle 反查；
- owning `anchor_handle` 本身是硬性 demand；不存在独立的 keepalive/demand guard；
- 托管来源由 URI manager 在 commit 时发布新版本；bindless 来源由开发者通过同一发布
  路径发布，不经过 URI/recipe；
- terminal recipe 的输出在 commit 时持久化到 slot；intermediate 输出只在 load plan
  中作为 `shared_owner` 传递，不进入 slot table，也不可被 acquire/anchor/
  prefetch 公开请求；
- snapshot 是不可变版本切面，保存固定版本并可独立存活；不同于按 URI 取值的
  `asset_set::snapshot`。现有 `asset_set` 路径在迁移完成前保留；
- 第一版不提供 snapshot 上 bindless 设置 anchor 内容的接口作为 bindless 资源主路径；bindless 内容
  应先发布到 bindless slot，snapshot 再固定当前版本。帧内瞬态内容直接使用
  `shared_handle`/`view`，不需要 anchor；
- prefetch 仅由托管 URI 容器 `prefetch_set` 表达；它内部通过 owning anchors 建立
  demand，但不向消费者暴露 anchor，不固定版本，也不产生 snapshot。

### 13.4 与临时 shared_handle 方案的关系（当前暂缓）

原计划让 scene::state 重构阶段临时保存 `resource::shared_handle<T>`，因此资源测试/
渲染测试需要先完成资源加载（以及 GPU mesh 形成）才能建立引用。当前决定先不采用
该过渡，只按 §13 的目标设计稳定 anchor handle；如果以后重新启用临时方案，必须：

- 只作为 scene::state 重构的过渡，不成为 scene schema 或资源 library 的最终契约；
- 不修改 `shared_handle` 去承载 anchor 的未加载/失败语义；
- scene::state 的纯状态测试尽量使用可注入/合成的引用；只有需要实际渲染内容的测试
  才等待 source/GPU ready；
- 允许后续将 scene::state 内的临时 shared_handle 表替换成 anchor handle，而不改变
  scene 对外语义。

### 13.5 验收和测试

至少需要覆盖：

- 加载前获得 handle，查询为 pending；发布后 resolve 到正确 typed content；
- reload 失败保留上一个成功版本，下一帧才解析到新版本；handle 身份不变；
- scene::state 持有一个 owner 时资源不被回收；最后一个 owner + fence 完成后释放；
- owning handle 和 scene 引用的硬性 demand 合并/释放语义；prefetch_set 内部
  anchors 参与 demand/owner 计数，但 prefetch_set 不固定版本、不产生 snapshot；
- 逻辑侧并发查询与 renderer resolve 的线程安全；
- 帧中 commit/reload 不改变已 pin 的 snapshot；下一帧只解析新版本；
- URI 资产、bindless `adopt`、bindless 先建 anchor 后发布三种来源至少各有一条端到端测试；
- `detail::slot` 的 binding 决定更新入口：URI slot 只能由 manager/loader 发布，
  bindless slot 只能由 bindless 发布能力更新；`shared_handle` 不携带来源；
- terminal 输出持久化并可被 snapshot 解析；intermediate 输出只出现在 plan 执行
  链路中，不能 acquire，也不会出现在 snapshot；
- producer 只接收/返回共享 owner 和所需 kind 元数据，`asset_data` 不再参与
  producer 输入输出；
- 最后一个 anchor 释放后 slot 进入 `pending_release` 并只入队一次；drain 前重新
  获得 anchor 时取消 pending；snapshot/`shared_handle` 释放完后旧版本自动析构；
- 当前不透明参考阶段的 scene::state 回归测试，以及切换 anchor 后的同一组 scene
  语义测试。

### 13.6 优先级与现有 TODO 的冲突

1. **P0：** 稳定 anchor handle 的身份/ownership/query/resolve 接口；这是 scene::state
   资源所有权重构的前置条件。
2. **P0/P1：** anchor→帧快照的解析和版本一致性；TODO3 只能内部化实现，不能删除
   snapshot 语义。
3. **TODO4** 已按设计确定：anchor_handle 自身是强持有/硬性 demand，不再新增
   guard 类型；GPU fence 仍由具体版本的 lease 管理。
4. **TODO2/TODO5** 可以在 anchor handle 稳定后继续；不要为了内部整理阻塞 anchor。
5. `shared_owner` 仍是低层类型擦除共享所有权，不承担 anchor 的加载状态和 manager
   demand；不要把 anchor 塞进 `shared_owner` 或 `shared_handle`。

### 13.7 anchor/版本层实施 TODO（2026-12-29）

- [x] 在 resource 库实现 `detail::slot_table` 与 `detail::slot` 的 bindless 路径：
  稳定/进程唯一身份、uri/bindless binding 分类、owner/demand 计数、资源可用性状态、
  当前 `shared_owner` 版本和线程安全查询；身份在加载前可分配。（2026-12-29）
- [x] 将 URI/recipe 的 terminal slot 创建和 commit 发布接到同一张 table：
  commit 为 terminal 定义建立 URI slot 并只向新 table 发布 terminal 版本；
  当时 intermediate 只在 load plan 内流转，不能被 request_anchor/prefetch 请求；
  后续语义已放宽为任意合法 URI 可绑定 future anchor，但 intermediate 仍不发布。
  （manager state -> slot table 的提交锁顺序已接线）
- [x] 明确并实现 `resource::manager` 作为公开 resource context：manager 拥有唯一
  `detail::slot_table`，同时拥有 recipe graph/load coordinator；bindless 资源经
  manager 的 bindless slot API 进入同一张 table，不进入 recipe graph；没有新增
  独立 resource::context 或第二张新 table。
- [x] 实现非模板 owning `anchor_handle`：复制/移动/析构、硬性 demand、最后 owner
  入队 pending_release；不提供内容直接解引用。
- [x] 区分 slot 逻辑 owner_count 与版本 `shared_owner` 的引用计数；实现
  `pending_release`（延迟一次性入队、drain 前可被新 owner 取消、drain 时锁外释放
  版本/记录），由 manager::pin 机会性 drain 和显式 reap_pending() 驱动；
  `shared_handle`/snapshot 不增加 slot owner 数，最后一个版本引用释放时自动析构
  版本；scene mesh cache 已接入帧边界 pin。
- [x] 实现不可变 snapshot：manager::pin 一次性固定一组 anchor，`resolve<T>()` 返回
  `shared_handle<const T>`；未 pin、无内容、类型不匹配返回空；snapshot 可独立于
  manager 存活并首次有单元测试覆盖。
- [x] 实现 bindless 资源路径：创建 bindless slot、`adopt` 初始版本、`publish` 后续
  版本；只接受 bindless slot 发布，URI/foreign slot 被拒绝；不经过 URI/recipe，
  snapshot 不提供 bindless setter 主路径。
- [x] 明确不引入独立发布 authority/writer：bindless slot 继续通过 manager 的
  `publish(anchor)` 更新，由 manager 归属和 bindless binding 约束发布。
- [x] 新 slot table 的 commit 只发布 terminal recipe 输出；intermediate 输出保留在
  plan 内并传给下游 producer，不进入新 table、不能被 request_anchor/prefetch 请求。
- [x] 移除 legacy intermediate 发布：intermediate 输出只保留在 load plan 内，
  legacy `asset_data` 表只发布 terminal；legacy acquire 对 intermediate target 明确
  返回 invalid_argument。公开 `asset_set`/`asset_set::snapshot` 已退役并删除。
- [x] 定义 terminal/intermediate role 变更策略：有 live anchor owner 时拒绝降级
  （device_or_resource_busy，graph/revision/generation 不变）；无 owner 时移除 URI
  slot；升级时重建 terminal slot；已补测试。
- [x] 把 producer 输入/输出迁移到 `shared_owner`（输入保留 recipe kind），按 TODO2
  收敛边界；把消费侧迁移到 `shared_handle`/anchor，`asset_data` 已删除。
- [ ] （render-core）在 render-core 让 scene::state 使用 owning anchor handle，并在 runtime 帧边界
  取得 snapshot；按 §13.5 补测试后再移除不透明 `scene::resource_handle` 过渡。
- [x] 更新 resource/render-core 的 design/module/todo 文档和仓库规则，标明设计与
  已落地/未落地边界。

## 14. 消费侧容器、snapshot 与 prefetch（2026-12-29）

> 设计见 [resource-set-design.md](resource-set-design.md)。当前 `asset_set` 同时
> 承担 manager demand、`uri → asset_data` 缓存和 snapshot 发布三种职责；目标是
> 拆分这三项，不再把 asset_set 作为新模型的目标消费者容器。

### 14.1 已确认方向

- snapshot 不必须从 asset_set 派生：由 manager/slot table 对一组 anchor 原子 pin
  出不可变版本切面，可独立于 asset_set/manager 存在；
- 新增强 demand 容器 **`anchor_set`**（名称可在实现前调整）：持有 owning
  `anchor_handle`，不保存 `asset_data` 或版本缓存；成员在帧边界批量替换；
- `anchor_set` 通过 manager 的 `pin()` 获取 snapshot；manager 是唯一版本来源，
  不做后台逐项同步；
- 重计算（派生 mesh/draw packet、GPU 上传等）在 manager 锁外完成；包含 snapshot
  和派生结果的 prepared frame state 在帧边界用一次指针切换发布，未准备好时继续
  使用旧 state；
- prefetch 是独立的托管 terminal URI 容器：内部为 URI 持有 owning anchor/demand，
  加入 URI 触发/保留加载，erase/destroy 即取消；它不固定版本、不产生 snapshot；
  非托管 prefetch 由开发者自己实现；
- 当前 `asset_set::acquire` 会建立 asset_lease demand、触发加载并保留值 map，因此
  不是纯 prefetch。保留 asset_set 作为 prefetch 需要重写它的语义；目标设计建议
  迁移完成后从公开消费面移除 asset_set 及 asset_set::snapshot。

### 14.2 实施 TODO

- [x] 在 resource 库增加独立的 immutable `snapshot` 类型和 manager/table 的
  `pin(anchors)`；snapshot 保存固定版本引用、generation 和缺失/不可用信息，
  可独立于 manager 读取和解析。
- [x] 实现 `anchor_set`：持有 owning `anchor_handle`、提供强 demand；支持帧边界
  一次替换全部成员（先取得新 anchor 再释放旧 anchor），不持有 asset_data/版本 map；
  `pin()` 返回独立 snapshot。
- [x] 提供 anchor_set 到 snapshot 的显式 pin 路径（`anchor_set::pin()`）。
- [ ] 在 table generation 和成员都未变化时复用已有 snapshot 指针；成员/版本在帧中
  的变化下一帧才可见。
- [ ] （render-core）设计并实现帧边界发布：由 render/runtime 在 manager 锁外准备
  派生数据，构造包含 snapshot 与派生结果的不可变 frame state，验证用一次指针切换
  发布以及准备失败时保留旧 state。
- [x] 实现 `prefetch_set`：插入 URI 时为该 terminal URI 取得并保留 owning
  anchor，erase/析构释放该 demand；验证加载完成后不会因零 owner 立即释放，
  取消后没有其他 owner 时进入 pending_release。它不导出 snapshot/固定版本。
  当前两者分别持有 owning anchors；未抽公共内部 demand 基类，也不公开继承/合并。
- [x] 迁移 runtime 的 URI 消费路径（例如 scene mesh cache）从
  `asset_set`/`asset_set::snapshot` 到 `anchor_set`/独立 snapshot（2026-12-29；
  render-core scene mesh cache 已迁移，未提交 terminal recipe 的绑定保持未锚定并逐帧
  重试）；公开 asset_set/asset_set::snapshot 已退役并删除。
- [x] 添加验收：无 asset_set 时可构造 snapshot；旧 snapshot 跨 publish 保持不变；
  anchor_set 批量替换无 demand 空窗；prefetch_set 的预取驻留由内部真实 demand
  维持且 erase/destroy 可取消；prefetch_set 不产生 snapshot；prepared state 未完成时
  不暴露半更新数据（scene mesh cache 测试与 anchor_set/prefetch_set 测试覆盖）。
