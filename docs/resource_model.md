# resource 数据模型 API 设计（API 骨架阶段）

> 状态：本阶段已实现纯数据结构与同步读取逻辑（构造/访问器、多 URI lease 需求计数、recipe revision 分配与 DAG 依赖边、manager 同步 acquire、range get、compute_updates、use_count、asset_set 的 acquire/update/get/pin）；manager 仍不加载、不发布 asset_data，acquire 返回的 handle 未 attach，`asset_set::update` 只能看到 null 值。加载、recipe 求值、asset_data 发布、generation 赋值、回收与后台任务仍**未实现**。
>
> 头文件：[version.hpp](../src/cyberverse/resource/version.hpp)、[kind.hpp](../src/cyberverse/resource/kind.hpp)、[asset_data.hpp](../src/cyberverse/resource/asset_data.hpp)、[detail/asset_slot.hpp](../src/cyberverse/resource/detail/asset_slot.hpp)（内部类型）、[asset_lease.hpp](../src/cyberverse/resource/asset_lease.hpp)、[asset_set.hpp](../src/cyberverse/resource/asset_set.hpp)、[recipe.hpp](../src/cyberverse/resource/recipe.hpp)、[manager.hpp](../src/cyberverse/resource/manager.hpp)  
> 测试：[resource_model_test.cpp](../test/resource_model_test.cpp)、[rtti_free_compile.cpp](../test/rtti_free_compile.cpp)

> URI 身份层（`uri` / `uri_literal` / `uno` / `kind` / `errc`）的架构、benchmark 与 TODO 见 [uri.md](uri.md)。

一句话总结：**URI 标识内部 asset；asset_data 用 kind 标签 + 私有类型擦除持有不可变数据（kind/create_by/recipe_hash/impl，不保存 generation）；asset_lease 是可合并的多 URI RAII 需求集合、不暴露 asset_slot 指针；manager 同步返回 (lease, load handle)，用 asset_data 的 shared_ptr 身份做增量更新；recipe_graph 是带传递 revision 失效的 DAG；asset_set 直接维护 uri→asset_data map，并在每次 pin 时复制出新 `asset_set::snapshot`。**

## 1. 目标与范围

本阶段的目标是在 `resource` 中固定数据模型的形状，并实现全部纯内存的同步语义：

- 固定数据模型（manager / asset_data / recipe graph / detail::asset_slot / asset_lease / asset_set / asset_set::snapshot / 计数器）的公开 API、所有权、生命周期、线程安全与不变量。
- `detail::asset_slot` 是不期望公开的内部类型；公开面只保留 asset_data/lease/manager/asset_set/asset_set::snapshot。
- acquire 固定为同步登记需求，并返回“租约 + 后台加载观测句柄”；后台加载本身是占位。
- manager 的读取接口固定为：单 URI `get`、带可选 generation 出参的 range `get`、基于 `shared_ptr<asset_data>` 指针身份的 `compute_updates`。
- asset_set 固定为：私有持有 demand lease 与 `uri→asset_data` map；acquire 只把 URI 以 null 插入，update 原地应用 manager diff，pin 每次复制 map 并创建新 asset_set::snapshot。
- 用编译期断言与结构测试验证设计可行：类型不虚、不依赖 RTTI、需求计数正确、revision 单调、lease 合并/重复 URI 语义一致、指针身份 diff 正确、API 形状可编译。

不在范围内：loader/producer 类型、recipe 载荷、VFS 读取、后台任务实现、asset_data 发布、manager 赋予 generation、回收、render-core 迁移。

## 2. 类型关系

```
manager（顶层 facade，持 shared_mutex + 私有 recipe_graph）
 ├── acquire(uri) -> tuple<asset_lease, execution::handle>
 │   acquire(span<const uri>) -> tuple<asset_lease, execution::handle>
 │       同步登记 demand；load 任务尚未实现，handle 未 attach
 ├── get(uri) -> shared_ptr<asset_data>
 ├── get(URI range, generation_type* out_generation = nullptr)
 │       -> unordered_map<uri, shared_ptr<asset_data>>
 ├── compute_updates(iterable<convertible to pair<uri, shared_ptr<asset_data>>>)
 │       -> manager::updates_diff{ generation, updated map<uri, asset_data> }
 ├── 观察者：contains / generation / asset_count / use_count(uri)
 ├── slots_ : unordered_map<uri, shared_ptr<detail::asset_slot>>
 │      └── detail::asset_slot（内部；shared_ptr 与 lease 共享所有权）
 │             ├── uri
 │             ├── shared_ptr<asset_data> data_（受 manager 锁保护）
 │             └── atomic<size_t> use_count（live lease 条数）
 └── recipes_ : recipe_graph（私有；本阶段无公开访问/注册入口）
        ├── nodes_ : unordered_map<uri, unique_ptr<recipe_node>>
        ├── edge_count_ / next_revision_
        └── recipe_node{ uri, revision,
                          dependencies : set<recipe_node*>,
                          dependents   : set<recipe_node*> }（DAG，无 label）

asset_data（final、不可复制/移动；私有 shared_ptr<void> impl_）
 ├── kind() / create_by() / recipe_hash()（recipe_hash 当前是 int 占位）
 ├── cast<kind K>() -> asset_data_impl_type_t<K>*（const/non-const）
 └── 不保存 generation；发布身份由 shared_ptr<asset_data> 指针身份表达

asset_lease（私有 unordered_map<uri, shared_ptr<detail::asset_slot>> slots_）
 ├── contains(uri) / size() / is_attached()
 ├── erase(uri) / erase(span<const uri>)
 ├── merge(const asset_lease&)   复制缺失条目；源不变
 └── merge(asset_lease&&)        移动缺失条目并消费源（重复项在源上释放并移除）

asset_set（manager* + asset_lease + map<uri, shared_ptr<asset_data>> data_ + 最近 update 的 generation）
 ├── acquire(uri) / acquire(span) -> runtime::execution::handle
 │       manager.acquire、merge lease、以 null try_emplace 新 URI
 ├── update() -> asset_set::update_result
 │       data_ 直接交给 manager.compute_updates -> 原地应用 diff
 ├── get(uri) -> shared_ptr<asset_data>（读取当前 map）
 └── pin() -> asset_set::snapshot（每次复制一次 map，创建新 asset_set::snapshot）

asset_set::snapshot（shared_ptr<const unordered_map<uri, shared_ptr<asset_data>>> + generation；
               不可变、可复制、并发只读安全；自持 asset_data 生命周期）
```

术语对应：原始需求中的 “entry” 在本文中指 asset；旧版 `instance` 类型、`make_instance`、`instance_impl_type(_t)`、`instance::generation()` 与 `no_generation` 已删除，替换为 `asset_data`/`make_asset_data`/`asset_data_impl_type(_t)`/`recipe_hash`；`asset_scope`、`instance_scope`、`manager::multi_get_result` 以及 `async_load`/`async_update`/`start_load`/`spawn_load` 均已从公开面移除。

`uri` 是 16 字节、trivially copyable 的身份 handle：函数入参与返回**优先按值传递**，不要新增 `const uri&` 参数。仅以下场景保留 `const uri&`：语言要求的复制构造/复制赋值，以及按引用暴露元素的范围/迭代器。

## 3. 逐类型说明

### 3.1 `version.hpp`

| 名称 | 说明 |
| --- | --- |
| `revision_type` | recipe 节点版本号，图级单调；`0` 是未分配哨兵 |
| `no_revision` | 取值为 `0`；`recipe_node` 在 graph 分配 revision 前使用它 |
| `generation_type` | manager 已发布 asset_data 表的 epoch；未来发布路径在写锁内推进 |
| `initial_generation` | 取值为 `0`；manager 发布第一个值之前的值 |

generation 不再记录在数据上：`asset_data` 没有 generation 字段，manager 只保留表级 epoch。

### 3.2 `asset_data.hpp`（含 `asset_data_impl_type`）

- `asset_data_impl_type<K>` / `asset_data_impl_type_t<K>` 定义在 **asset_data.hpp**（kind.hpp 保持纯 kind 目录）。主模板**没有**默认 `type`：某个 kind 未注册实现类型时，`make_asset_data<K>`/`cast<K>` 直接编译失败。特化由数据类型的拥有方在 `cyberverse::resource` 命名空间内提供。
- `create_kind { manual, recipe }`：`manual` 表示代码直接创建、不会被 recipe 刷新；`recipe` 表示由 recipe 节点创建，并记录该节点的 recipe hash。
- `asset_data`：**final、非多态、无虚函数、不可继承、不可复制/移动**。私有字段为 `kind_`、`create_by_`、`recipe_hash_`（当前是 `int` 占位）、`std::shared_ptr<void> impl_`；不提供 `data()` 或任何 `void*` 出口，也不保存 generation。
- `make_asset_data<K>(create_kind, int recipe_hash, asset_data_impl_type_t<K>) -> std::shared_ptr<asset_data>` 是唯一构造入口：把 impl 值 move 进 `std::make_shared<T>`，以 `shared_ptr<void>` 保留正确 deleter，再经 `detail::asset_data_access` 私有 seam 构造 `asset_data`。工厂要求 impl 为可移动对象类型。
- recipe hash 由调用方显式传入：manual 传 `0`，recipe 传非 0 占位值；工厂绝不自行生成。该关系在 debug 构造中断言：`create_by == recipe ⇔ recipe_hash != 0`。后续引入专用 recipe hash 类型时，字段、工厂参数与 `recipe_hash()` 一起改型。
- `cast<K>()`：`kind() == K ? static_cast<asset_data_impl_type_t<K>*>(impl_.get()) : nullptr`；不匹配返回 `nullptr`，**不使用 RTTI**。const 重载返回 const 指针；非 const 重载保留可变访问，但文档要求发布后不要跨视图并发修改。
- 构造断言：`kind != kind::undefined`、impl 非空、recipe hash 与 create_kind 的关系成立。
- 发布身份：同一个已发布值始终是同一个指针，重新发布产生新指针；`compute_updates` 依赖这一点，而不是比较内容或 generation。

### 3.3 `detail/asset_slot.hpp` 与 `asset_lease.hpp`

`detail::asset_slot` 是**内部类型**：伞形头不包含它，公开头只前向声明；测试和上层模块不得命名它。它由 manager 用 `std::make_shared` 创建，并同时被 manager 的 `slots_` map 与 `asset_lease` 的 `shared_ptr` 持有。

- `detail::asset_slot`：与 URI 一一对应，保存 `uri`、`shared_ptr<asset_data> data_`（nullptr 表示未加载）与原子 `use_count`。类型不可复制/移动（atomic 成员）。`data_` 私有，只有 manager 能在锁内读写；`add_use()`/`remove_use()` 私有，只有 `asset_lease` 调用。
- `manager::use_count(uri)` 是公开的只读诊断观察接口：返回该 slot 当前的 lease 需求计数，缺失返回 0；它不登记需求、不创建 slot。
- `asset_lease`：可持有**多个** URI 的 RAII 需求集合，私有字段为 `std::unordered_map<uri, std::shared_ptr<detail::asset_slot>> slots_`。每个唯一 URI 恰有一条需求引用；构造/复制/合并会增加 `use_count`，erase/析构会减少。
- 公开接口：`is_attached()`（非空）、`size()`（唯一 URI 数）、`contains(uri)`、`erase(uri)`、`erase(std::span<const uri>)`、`merge(const asset_lease&)`、`merge(asset_lease&&)`。slot 指针**完全私有**。
- 拷贝/移动：复制构造逐条 `add_use`（分配失败时已加计数回滚）；移动构造/赋值转移 map，不改变计数，source 变空；复制/移动赋值语义相同。所有方法都**不是线程安全的**（计数本身是原子）。
- `merge(const asset_lease&)`：按 URI 求并集，目标已有则跳过；源保持不变，其重复需求仍由源持有。整个操作幂等（重复调用不会多加计数）。
- `merge(asset_lease&&)`：目标缺失的 URI 转移 shared_ptr 与需求引用；目标已有的 URI 在源上 `remove_use()` 后移除。成功后源 lease 为空，因此 move merge 是“完全消费源”；`this == &other` 为 no-op。
- `erase`/析构只做原子减，不清 `data_`、不从 manager erase；回收仍留给未来的 manager update pass。merge 假设来源与目标来自同一个 manager，URI 冲突时目标优先。
- 拷贝和 merge 会分配、可能抛 `std::bad_alloc`（拷贝构造强保证、merge 基本保证）；erase、release、移动和析构不分配、不抛异常。lease 通过 shared_ptr 可以在 manager 销毁后继续存活，析构仍然安全。

### 3.4 `recipe.hpp`

- `recipe_node`：graph 私有创建，持有 `uri`、`revision_type` 与两组只读邻接视图：
  - `dependencies()`：本节点依赖的节点（recipe 的输入）；
  - `dependents()`：依赖本节点的节点。
  - 类型为 `recipe_node::node_set = std::unordered_set<recipe_node*>`；迭代顺序 unspecified，视图在下一次边增删或 graph 销毁后失效。
  - 节点不可复制/移动，地址由 `unique_ptr` 保持稳定；边指向同一 graph 内的节点，节点不删除，因此指针不会悬空。
- 边：有向、无标签/端口、仅连接 `recipe_node`；方向为 `dependent -> dependency`。不支持指向没有 recipe 的外部 asset；这类输入留给未来的 recipe payload/producer。
- `recipe_graph::add_dependency(dependent, dependency)`：
  - 重复边、自依赖、会形成环的边返回 false，图、边数、revision 计数都不变。
  - 成功时同时更新 `dependent.dependencies_` 与 `dependency.dependents_`，`edge_count() + 1`，并 bump `dependent` 及其全部传递 dependents。
- `recipe_graph::remove_dependency(...)`：边不存在返回 false；成功时同步擦除两侧邻接、`edge_count() - 1`，并 bump `dependent` 及其传递 dependents。
- revision：图级计数器从 `1` 起。**节点分配**消耗 1 个；**`update(node)` 或成功的边增删**为“直接修改的节点”消耗 1 个，并为每个传递 dependent 各消耗 1 个，diamond 路径去重。直接节点先取得 `next_revision()`，其余受影响节点随后取得唯一值；`next_revision()` 因此按受影响节点数前进。重复边/自依赖/环/删除不存在边不消耗 revision。
- 环检测在插入前完成；受影响集合也在修改前收集，第二次邻接插入失败会回滚第一次插入。`bad_alloc` 时图、邻接、revision 与计数器均不变（强保证）；边增删与 update 的复杂度为 O(V+E)。
- 本阶段仍无 recipe 载荷（producer/loader/源 URI）、节点删除、边 label/port、拓扑序 API 与 manager 公开注册接口。

### 3.5 `manager.hpp`

顶层 facade：`shared_mutex` + `unordered_map<uri, shared_ptr<detail::asset_slot>> slots_` + 私有 `recipe_graph` + atomic `generation_type`。

| 接口 | 返回值 | 说明 | 本阶段 |
| --- | --- | --- | --- |
| `acquire(uri)` | `tuple<asset_lease, execution::handle>` | 同步命中 shared lock；miss 升级 unique lock 插入 slot；返回单 URI lease + load 观测句柄 | 已实现（handle 未 attach） |
| `acquire(std::span<const uri>)` | `tuple<asset_lease, execution::handle>` | 全命中 shared lock，首次 miss 升级；按唯一 uri 合并，无顺序保证 | 已实现（handle 未 attach） |
| `get(uri)` | `shared_ptr<asset_data>` | shared lock；缺失/未加载返回 null | 已实现 |
| `get(URI range, generation_type* out_generation = nullptr)` | `unordered_map<uri, shared_ptr<asset_data>>` | 单次 shared lock；每个唯一 uri 一项；可选写出当时 generation | 已实现 |
| `compute_updates(range)` | `manager::updates_diff` | 任意 input range，元素可转换为 `pair<uri, shared_ptr<asset_data>>`；只返回指针身份不同的条目 | 已实现 |
| `use_count(uri)` | `size_t` | shared lock；缺失返回 0 | 已实现 |
| `contains(uri)` / `generation()` / `asset_count()` | 观察者 | shared lock / 原子 | 已实现 |

`updates_diff` = `{ generation_type generation; std::unordered_map<uri, std::shared_ptr<asset_data>> updated; }`。

- `updates_diff::updated` 只在“调用方持有的 asset_data 指针 ≠ 当前发布指针”时包含该 URI；值为当前 asset_data，**可以为 null**（当前未加载）。调用方应清空自己的值但保留 URI/需求。
- 比较是**指针身份**，不是内容比较：`asset_data` 不可变，每次发布产生新对象，因此同一指针表示未变化，不同指针（包括 null）表示变化。null held + null current 不产生条目。
- `compute_updates` 遍历输入 range 一次，不复制/物化输入；只有变化项分配结果节点。`asset_set` 直接把自身 `data_` map 传入，实现零 map 拷贝。
- `slots_` 的值是 `shared_ptr<detail::asset_slot>`；manager 用 `find_or_create_slot_locked` 分配并插入。`latest_data_of` 是 manager 私有静态 helper，定义在 `manager.cpp`，使公开头可以保持 `detail::asset_slot` 不完整，同时让内联 `get`/`compute_updates` 能读取当前值。
- `acquire` 是**刻意同步的纯内存登记**：哈希查找 + 原子 lease 计数 + 每个唯一 uri 一条 lease-map 节点，未命中时才插入 slot。它会启动后台 load（当前占位），因此返回 `execution::handle`；没有任何 async/start/spawn load 入口。
- 单条命中路径只持 shared lock 并返回单 URI lease；miss 时释放 shared lock、取 unique lock 插入 slot 后返回。批量版本在全部命中时只持 shared lock；首次 miss 时释放 shared lock 并继续用 unique lock 处理剩余 uri。批量 lease 以 uri 为键，所以重复 uri 只产生一条需求；先前已经构造的需求使 `use_count >= 1`，两段锁之间不会被回收。
- 批量分配异常时，已构造的 lease 随对象析构释放计数；已创建但未持有需求的 slot 留在 map 中（demand 为 0），等待未来 update pass 回收。
- `get(uri)` 返回当前 `data_` 的 `shared_ptr` 拷贝；`get(range, out_generation)` 在单次 shared lock 内同时读取 generation 与全部 `data_`，可选写出 generation；两者都不登记需求、不创建 slot。
- `generation()` 原子 acquire load；未来发布路径必须在独占锁内先推进计数器取得本次发布的 epoch，替换 slot 的 `data_`。数据本身不携带 generation，调用方以 `compute_updates` 的指针比较判断变化。
- **不提供 `recipes()` 访问接口**；recipe 注册/查询与 update 实现一起留到下一阶段。
- 生命周期：manager 必须比 `asset_set` 与所有 acquire 调用活得久；lease 通过 shared_ptr 共享 slot 所有权，可以在 manager 销毁后继续存在并安全析构。

### 3.6 `asset_set.hpp`（含 `asset_set::snapshot`）

`asset_set` 是需求跟踪与快照发布 facade，取代已删除的 `asset_scope` / `instance_scope`：

- 字段：`manager* source_`、私有 `asset_lease leases_`、`std::unordered_map<uri, std::shared_ptr<asset_data>> data_`、最近一次 update 的 `generation_type generation_`。它**不持有 `asset_set::snapshot`**；move-only，**不内部同步**。manager 必须活得比它久。
- 构造：把 `generation_` 初始化为 `source.generation()`，使首次 `pin()` 有 manager 当前代际。
- `acquire(uri)` / `acquire(span<const uri>) -> runtime::execution::handle`：调用 `manager::acquire` 得到 `(lease, handle)`，把 lease merge 进私有需求集合，对每个未跟踪 URI 执行 `data_.try_emplace(uri, nullptr)`，返回 handle。已有 URI 的值不会被重置为 null；重复 acquire 只由 manager 临时 lease 承担并立即被 move merge 消费，净需求保持一条。
- `update() -> asset_set::update_result`：
  - 直接把 `data_` 传给 `source_->compute_updates`；manager 按 `shared_ptr` 身份比较，只返回变化项。
  - 对 `diff.updated` 逐项 `data_.insert_or_assign(uri, value)`（null 清空值但保留 URI）；记录 `generation_ = diff.generation`。
  - `updated = !diff.updated.empty()`；`updated_count = diff.updated.size()`；`acquired_count = data_.size()`；`loaded_count` 统计非空值；`missing_count = acquired_count - loaded_count`。
  - 不做 no-op 快路径，不缓存上一次结果；每次 update 一次 manager shared lock。
- `get(uri)`：直接读取 `data_`（不是 `asset_set::snapshot`）；未 acquire 或未加载返回 null。
- `pin() -> asset_set::snapshot`：每次调用都 `std::make_shared<asset_set::snapshot::data_map>(data_)` 复制一次 map，再用 `generation_` 构造新 `asset_set::snapshot`；不是 noexcept。已 pin 视图不随后续 acquire/update 变化。
- `update_result` 字段：`updated`（至少应用了一条变更，含清空为 null）、`generation`、`acquired_count`、`loaded_count`、`updated_count`、`missing_count`；满足 `loaded_count + missing_count == acquired_count`。

`asset_set::snapshot` 是不可变、可复制、版本固定的视图：

- 持 `shared_ptr<const unordered_map<uri, shared_ptr<asset_data>>>` + `generation_type`；map 在构造后不再修改。公开别名 `asset_set::snapshot::data_map`。
- map 包含 pin 时的全部已获取 URI；未加载值为 null。`size()` = 已获取 URI 数，`contains()` = 是否在 map，`get()==nullptr` 表示未加载。
- 视图持有 map 与各 asset_data 的 `shared_ptr`，可在 asset_set/manager 销毁后继续使用；不可变，可并发只读。

## 4. 建议使用时序

```
// acquire：同步登记 demand，load 是占位，handle 未 attach
auto [lease, load] = manager.acquire(uri);
auto [batch_lease, batch_load] = manager.acquire(uris);
lease.merge(std::move(batch_lease));          // 合并需求集
auto demand = manager.use_count(uri);         // 诊断：当前 lease 数

// 读取当前 asset data / 一次性读取多 URI 并取 generation
auto single = manager.get(uri);
generation_type generation = initial_generation;
auto values = manager.get(uris, &generation);

// 增量更新：只拿指针身份不同的条目
std::unordered_map<uri, std::shared_ptr<asset_data>> held;
auto diff = manager.compute_updates(held);

// asset_set：请求、原地更新、pin 新快照
asset_set set{ manager };
auto load_handle = set.acquire(uris);         // 跟踪 uri→null
auto result = set.update();                   // 应用 diff，记录 generation
auto frame = set.pin();                       // 每次复制 map 的新快照
frame.get(uri);                               // 同一视图内强一致
set.get(uri);                                 // 当前跟踪值

// 后台 load / asset data 发布仍未实现；handle 当前未 attach。
```

## 5. 并发、锁与生命周期

| 对象 | 同步方式 | 说明 |
| --- | --- | --- |
| `manager::slots_`、`detail::asset_slot::data_` | `shared_mutex` | `get` (single/range)、`compute_updates`、`contains`、`asset_count`、`use_count` shared；`acquire` 命中 shared、miss/创建 unique；未来发布/回收 unique |
| `detail::asset_slot::use_count` | atomic | lease 的构造/复制/移动/erase/析构无锁递减；回收判定在 unique lock 内做 |
| `manager::generation_` | atomic | acquire load；发布在 unique lock 内推进 epoch 并替换 slot 的 `data_` |
| `asset_data` | 不可变（构造后） | 并发 const 访问安全；非 const `cast` 的可变访问需外部同步 |
| `recipe_graph` | 无内部同步 | 必须与未来 update pass 外部串行；manager 不公开访问 |
| `asset_lease` | 无内部同步 | map 操作需单线程或外部串行化；计数是原子 |
| `asset_set` | 无内部同步 | 单线程或外部串行化；map/lease/asset_set::snapshot 均由它持有 |
| `asset_set::snapshot` | 不可变 | pin 后不再修改；可复制、并发只读安全 |
| 后台 load | 未实现 | acquire 不创建线程；返回未 attach 的 handle |

生命周期硬约束：

1. manager 必须比 `asset_set` 和所有 acquire 调用活得久；lease 通过 shared_ptr 可在 manager 销毁后继续存活并安全析构。
2. slot 由 shared_ptr 共享持有，地址由堆保证稳定；lease 在其生命周期内始终能安全访问 slot。
3. `get()` / `pin()` 返回的 `shared_ptr<asset_data>` 与 asset_set::snapshot 让旧版本数据在调用方持有期间继续存活。
4. 每个 `make_asset_data` 产出的对象身份唯一；其发布 epoch 属于 manager 表级 generation，不记录在数据上，旧值由 shared_ptr 最后一个持有者释放。

## 6. 不变量

1. `asset_data::kind()` 非 `undefined`，且与 impl 的实际类型对应；`cast<K>` 依赖该一致性。
2. `create_by == create_kind::recipe` ⇔ `recipe_hash != 0`（`recipe_hash` 为 int 占位）。
3. `recipe_graph` 的 revision 从 1 开始、图内唯一且单调；节点分配消耗一次，`update`/边增删按“直接节点 + 传递 dependents”的数量消耗。
4. 每个 `asset_set::snapshot` 的键集合 == pin 时 `asset_set` 的 map 键集合；其 generation 是最近一次 update 记录的 generation。
5. lease 存活 ⇒ 对应 slot 的 `use_count >= 1`；`use_count == 0` 是回收的必要条件。
6. 单个 `asset_lease` 内每个 uri 至多一条需求引用；`manager::acquire(span)` 的 lease 大小等于输入中唯一 uri 数（≤ 输入条数）。
7. `manager::get(range, out_generation)` 的 map 条数等于输入 range 中唯一 uri 数；缺失/未加载为 null；generation 与值在同一 shared lock 内取得。
8. `manager::use_count(uri)` 等于当前所有 lease 中该 uri 的条目数；slot 不存在时为 0。
9. `manager::compute_updates(held)` 中 `updated` 的键恰为“held 指针 ≠ current 指针”的 URI；null 与 null 视为相等，当前无数据时值为 null；`generation` 与这些值在同一 shared lock 内取得。
10. `asset_set` 的 map 键集只增不减（acquire 只插入，update 不清键）；`loaded_count + missing_count == acquired_count`。
11. manager 的 `generation()` 单调递增；发布后任何新 asset_data 的指针与旧指针不同，旧指针值由 shared_ptr 持有者继续使用。
12. `recipe_graph` 的依赖关系是 DAG：`add_dependency` 不会产生环；每条边同时存在于 `dependent.dependencies()` 与 `dependency.dependents()`，`edge_count()` 等于所有 `dependencies().size()` 之和。
13. 直接修改的 recipe 节点 revision 严格递增；全部受影响节点的 revision 两两不同；diamond 中一个节点只 bump 一次。
14. `update(node)` 或边增删后，节点及其全部传递 dependents 都获得新 revision；依赖更新会使所有依赖它的 recipe 值失效。

## 7. 设计审查

### 7.1 可行性

- 全部头文件在 C++23 下编译通过（AppleClang，无告警）；每个头文件可单独包含。
- `asset_data` 是 final、非多态、无虚析构、不可复制/移动；工厂 + 私有 seam 的创建路径已验证。
- `detail::asset_slot` 只被 `manager.cpp` 与 `asset_lease.cpp` 包含；公开头只前向声明，umbrella 不暴露它。
- `manager::get` 与 `compute_updates` 的范围模板通过 `latest_data_of()` seam 读取 `data_`，因此在公开头中无需 `detail::asset_slot` 完整类型。
- `asset_lease` 的 `unordered_map<uri, shared_ptr<detail::asset_slot>>` 在公开头中只依赖 shared_ptr（指向不完整类型）和 uri，因此头文件可以独立包含。
- `compute_updates` 直接接受调用方的 `unordered_map<uri, shared_ptr<asset_data>>`，`asset_set` 无需构造 transform view；测试覆盖了 map 直接传参与 pair 序列两种形态。
- recipe 的正反邻接始终对称，`edge_count()` 与所有 `dependencies().size()` 之和一致；重复边/自依赖/直接与间接环均被拒绝且不消耗 revision；diamond 更新只 bump 一次；传递 bump 经测试覆盖。
- 不依赖 RTTI：`cyberverse_resource_rtti_free_probe` OBJECT 目标以 `-fno-rtti` 编译包含伞形头、工厂、cast 与 manager 的 TU。
- `/tmp` 下全部 ctest 通过（当前 31 个 ctest 用例，其中 10 个数据模型用例，以及 RTTI-free 探针与 URI 层用例）。

### 7.2 相对原始需求的 API 增补 / 变更

| 项 | 原因 |
| --- | --- |
| `version.hpp` 的 `revision_type`/`generation_type` 与 0 常量 | recipe/manager/asset_set::snapshot 都需要具名计数器；`no_generation` 随 instance 删除 |
| `create_kind` + `to_string` | 记录 asset_data 来源，便于诊断 |
| `asset_data` 的 `recipe_hash` 字段 + `recipe_hash()` | 记录产生该值的 recipe 内容身份；当前为 int 占位，0 表示 manual |
| `asset_slot` 移入 `detail/asset_slot.hpp` 并改名为 `detail::asset_slot` | slot 不是公开类型 |
| `manager::slots_` 使用 `shared_ptr<detail::asset_slot>` | lease 与 manager 共享所有权，lease 可长于 manager |
| `asset_lease` 改为多 URI 需求集合 | 一次 acquire 可返回多个 uri；merge 支持增量需求 |
| `merge(asset_lease&&)` 消费源、释放重复项 | move 语义完整：源结束后为空，避免调用方误以为仍持有重复需求 |
| `manager::acquire` 返回 `tuple<asset_lease, handle>` | 需求登记与后台加载观测合并为一次调用 |
| 删除 `async_load` / `async_update` / `start_load` / `spawn_load` | acquire 自带 load handle；不再暴露多套加载入口 |
| `manager::get(range, out_generation)` 返回 map | 删除 `multi_get_result`，调用方按需取 generation |
| `manager::compute_updates` + `updates_diff` | 用 `shared_ptr<asset_data>` 指针身份做增量更新，零拷贝遍历调用方 map |
| `asset_set` 直接持 map + 每次 pin 复制 asset_set::snapshot | update 原地更新；pin 提供独立一致视图；避免长期持有 asset_set::snapshot 的写时复制歧义 |
| `asset_set::update_result` 字段重命名 | `updated` 表示是否有变更；`_count` 与 `acquired_count` 表达实际语义 |
| `recipe_node` 正反邻接表 + `recipe_graph::add_dependency`/`remove_dependency`/`edge_count` | 引入有向 DAG 依赖；边只连接 recipe_node，无 label；环检测与对称邻接维护 |
| 传递性 revision bump（`update`/边增删） | 依赖变化自动使 dependent 及其传递 dependents 失效，兼容未来的 recipe hash/revision 比较 |

### 7.3 缺口与风险（下一阶段处理）

- **F1 后台 load 是占位**：acquire 返回的 handle 未 attach；没有线程、任务或加载器。
- **F2 manager 不发布 asset_data**：`generation_` 恒为 0，`get` 与 `compute_updates` 只能看到 null；测试无法覆盖“held 指针 == current 非空指针”与“发布后指针变化”分支。
- **F3 asset_set::update 的 null 分支**：diff 中的 null 会清空值但保留键；由于 manager 不发布/卸载，当前无法在真实 manager 上触发该分支，只有 compute_updates 的单测覆盖。
- **F4 compute_updates 输入约定**：调用方负责 URI 唯一；重复项由结果 map 去重，且不同 held 指针的重复项结果取决于遍历顺序。
- **F5 异常保证**：asset_set::update 逐个 `insert_or_assign`，分配失败时 map 可能部分更新、generation_ 不推进；只提供基本保证。
- **F6 pin 成本**：每次 pin 复制整张 map（O(n) 节点分配 + shared_ptr 计数）；调用方应按帧/使用边界 pin，而不是每 URI pin。
- **F7 acquire 分配成本**：批量 acquire 为每个唯一 uri 分配 lease 节点；超大 N 需要 profile，必要时加同步分块 API。
- **F8 回收仍无入口**：lease 析构/erase 只做原子减；slot/asset_data 的释放留给未来 manager update pass。
- **F9 指针身份 diff 的全局 epoch**：asset_set 仍记录 manager 表级 generation；diff 本身只看 URI 对应值，未来可再加 per-asset 版本/变更集优化。
- **F10 发布路径不可测**：发布未实现，单测只能验证工厂携带 recipe hash、null 值语义与“held 非空 vs current null”分支。
- **F11 recipe 载荷与求值缺失**：图已有 DAG 依赖边，但节点仍只有 uri/revision，没有 producer/loader/源 URI；没有节点删除、边 label/port、拓扑序 API，manager 私有持有图且无公开注册接口。求值器需要自行基于 `dependencies()` 做 DFS/拓扑排序。
- **F12 recipe hash 尚未落地**：`asset_data::recipe_hash()` 目前是 int 占位，manual 用 0；严格的 canonicalization/碰撞契约见 [todo.md](todo.md)。
- **F13 recipe 传播成本**：`update` 与边增删每次遍历传递 dependents，复杂度 O(V+E)；深链/大图热重载可能需要改成 dirty 集合或增量传播。
- **F14 revision 顺序不保证拓扑**：直接节点先取得 revision，其余受影响节点顺序 unspecified；只保证全部受影响节点 revision 唯一且各自递增，不保证 dependency revision < dependent revision。
- **F15 失败面**：不扩展 `errc`；失败经 handle 的 failed()/`update_result` 表达，错误类型下一阶段再定。

## 8. 本阶段的实现边界

实现布局：按**成员复杂度**决定放哪里，而不是按类一刀切——默认特殊成员、平凡构造、单行访问器/观察者（包括一次加锁的 map/atomic 读，如 manager 的 `get`/`contains`/`generation`/`asset_count`、asset_lease 的 `is_attached`/`size`/`contains`、asset_set 的 `get`、recipe 节点的 `dependencies`/`dependents`）内联在头文件；带锁切换、分配、去重、多步状态或异步操作入口的实现放在对应 `.cpp`（manager 的 acquire/observation 入口在 `manager.cpp`，lease 的拷贝/移动/合并/erase 在 `asset_lease.cpp`，asset_set 的 acquire/update/pin 在 `asset_set.cpp`，recipe 的边增删/环检测/传递 revision 在 `recipe.cpp`）。范围 `get` 与 `compute_updates` 模板因需在调用点实例化而定义在 `manager.hpp`，并通过 `manager::latest_data_of()` 的 out-of-line seam 读取 `detail::asset_slot::data_`。`detail::asset_slot` 与 `detail::uri_syntax` 是内部支持头。resource 是编译型静态库，不是 header-only 库。

已实现（纯机械语义）：

- 值存储与访问器；`make_asset_data` 类型擦除、recipe hash 原样携带与 `cast`；`create_kind` 名称。
- 多 URI `asset_lease`：需求计数、`contains`/`size`/`erase`/`merge`、拷贝/移动、move merge 重复项消费、异常回滚。
- `recipe_graph`：revision 分配、节点查询、DAG 依赖边（`add_dependency`/`remove_dependency`/`edge_count`）、自依赖/重复边/环拒绝、正反邻接维护、传递性 revision bump。
- `manager`：`get(uri)`、`get(range, out_generation)`、`compute_updates` + `updates_diff`（指针身份）、`contains`/`asset_count`/`use_count`、同步 `acquire` 返回 tuple（重复 uri 合并、首次 miss 升级、未 attach handle）、`find_or_create_slot_locked`、`latest_data_of`。
- `asset_set`：私有 lease + `uri→asset_data` map + generation；acquire 合并需求并插入 null；update 直接传 map 应用 diff；get 读取当前 map；pin 每次复制 map 创建新 asset_set::snapshot。

占位（函数体返回空/默认值，注释写明真实语义）：

- manager acquire 的后台 load 任务与 handle attach。
- asset_data 发布、manager 赋予 generation、回收（未来 update pass）、recipe 载荷/求值/刷新与失败上报、recipe 注册。
- `asset_set::snapshot` 的发布者目前只有 asset_set::pin；没有异步发布路径。

## 9. 下一阶段待决问题

1. acquire 的后台 load 如何执行（scheduler/task）、handle 何时 attach、取消/失败如何映射到 handle。
2. manager 发布 asset_data 的时机、generation 推进顺序与 slot `data_` 替换顺序；发布后 `get`/`compute_updates` 的非 null 与指针变化分支测试。
3. asset_set 是否需要在 update 前后维护增量 loaded/missing 计数以提供 O(changed) 统计，而不是每次 O(n) 遍历。
4. pin 的复制成本是否可接受，是否需要双缓冲/共享 map 的写时复制快照替代“每次复制”。
5. compute_updates 是否需要 removed 列表或 per-URI 变更原因，当前以 null 值表达清空。
6. 需求集 release/replace：`asset_lease::erase` 已提供底层能力，asset_set 是否需要公开缩小需求的 API。
7. 大批量 acquire 的基准与同步分块 API 是否需要。
8. recipe 载荷（producer/loader/源 URI、边 label/port）如何进入 `recipe_node`；求值器如何基于 DAG 做 dependency-first 拓扑排序、manager 如何注册与热重载 recipe。
9. 当前传递 revision bump 的 O(V+E) 成本是否需要 dirty 集合/增量传播；节点删除是否需要引入。
10. 专用 recipe hash 类型的 canonicalization、长度与碰撞校验如何替换当前的 int 占位。
11. render-core 从旧 `binding/ref/uri_registry` 迁移到 `asset_data_impl_type` + manager/asset_set 方案。

## 10. 构建与测试

```bash
cmake -S . -B /tmp/cyberverse-resource-model-test \
  -DCYBERVERSE_RESOURCE_BUILD_BENCHMARKS=OFF \
  -DCYBERVERSE_STDEXEC_DIR="$PWD/build/_deps/stdexec-src" \
  -DFETCHCONTENT_SOURCE_DIR_RAPIDS-CMAKE="$PWD/build/_deps/rapids-cmake-src" \
  -DFETCHCONTENT_SOURCE_DIR_CATCH2="$PWD/build/_deps/catch2-src"
cmake --build /tmp/cyberverse-resource-model-test -j 8
ctest --test-dir /tmp/cyberverse-resource-model-test --output-on-failure
```

测试分三层：

- 编译期契约：`static_assert` 钉住 asset_data 非多态/final/工厂/cast/无 generation 访问器、`asset_data_impl_type`、manager acquire tuple、range get 返回 map、`compute_updates` 接受 pair 序列与调用方 map、`updates_diff` 形状、`multi_get_result` 与 async/start/spawn load 入口不存在、asset_set 的 acquire/update/get/pin 形状与 `update_result` 字段、recipe 的依赖视图/边 API、asset_set::snapshot 可复制、lease 不暴露 `get()`。
- 运行时结构：lease 需求计数平衡（acquire/拷贝/移动/合并/erase/析构）与 copy/move merge 的重复 URI 行为、manager acquire tuple、range get 的 generation 出参、compute_updates（指针身份比较、map 直接传参、pair 序列）、asset_set 的 acquire/update/pin（含 pin 后旧视图不增长、重复 acquire 不重复需求）、recipe DAG（重复/自依赖/直接与间接环拒绝、diamond 去重 bump、边删除与正反邻接一致）。
- RTTI 探针：`cyberverse_resource_rtti_free_probe` 以 `-fno-rtti` 编译公共头（OBJECT 目标，不链接）。
