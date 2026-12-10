# resource 数据模型 API 设计（API 骨架阶段）

> 状态：本阶段完成 detail 化与 manager state 收拢。公开面只保留 `asset_data`/`asset_lease`/`asset_set`/`asset_set::snapshot`/`desc::recipe`/`producer_base`/`manager`；recipe graph/node/definition/load plan、`asset_slot_set`、`load_coordinator` 等都在 `detail`；manager 私有嵌套 `manager::state`（graph + slots + 一把 mutex）并持有 `detail::producer_registry`，asset 查询/acquire 通过 `detail::asset_slot_set` 转发；manager 的 `contains`/`generation`/`use_count` 改名为 `asset_contains`/`asset_generation`/`asset_use_count`。manager 持有 producer_registry 与 load_coordinator，已实现 `spawn_upsert_recipe`、coordinator 队列/plan 派生/claims admission/波前 producer 执行/成功提交（含发布与 generation 推进）/取消/进度；执行由 `detail::load_executor` 按 `load_plan` 依赖深度分波并发，失败为整 plan 单失败域且不 commit。`manager::acquire` 已接入按需加载：登记 demand 后只对缺数据目标提交 acquire request，已发布目标直接完成；handle 类型为 `handle<std::expected<void, std::error_code>>`。
>
> 头文件：[version.hpp](../src/cyberverse/resource/version.hpp)、[kind.hpp](../src/cyberverse/resource/kind.hpp)、[asset_data.hpp](../src/cyberverse/resource/asset_data.hpp)、[asset_lease.hpp](../src/cyberverse/resource/asset_lease.hpp)、[asset_set.hpp](../src/cyberverse/resource/asset_set.hpp)、[desc/recipe.hpp](../src/cyberverse/resource/desc/recipe.hpp)、[producer_base.hpp](../src/cyberverse/resource/producer_base.hpp)、[manager.hpp](../src/cyberverse/resource/manager.hpp)；内部类型：[detail/asset_slot.hpp](../src/cyberverse/resource/detail/asset_slot.hpp)、[detail/asset_slot_set.hpp](../src/cyberverse/resource/detail/asset_slot_set.hpp)、[detail/recipe_node.hpp](../src/cyberverse/resource/detail/recipe_node.hpp)、[detail/recipe_definition.hpp](../src/cyberverse/resource/detail/recipe_definition.hpp)、[detail/recipe_graph.hpp](../src/cyberverse/resource/detail/recipe_graph.hpp)、[detail/load_plan.hpp](../src/cyberverse/resource/detail/load_plan.hpp)、[detail/load_request.hpp](../src/cyberverse/resource/detail/load_request.hpp)、[detail/load_claims.hpp](../src/cyberverse/resource/detail/load_claims.hpp)、[detail/load_job.hpp](../src/cyberverse/resource/detail/load_job.hpp)、[detail/load_coordinator.hpp](../src/cyberverse/resource/detail/load_coordinator.hpp)、[detail/producer_registry.hpp](../src/cyberverse/resource/detail/producer_registry.hpp)
> 测试：[resource_model_test.cpp](../test/resource_model_test.cpp)、[rtti_free_compile.cpp](../test/rtti_free_compile.cpp)

> URI 身份层（`uri` / `uri_literal` / `uno` / `kind` / `errc`）的架构、benchmark 与 TODO 见 [uri.md](uri.md)。

一句话总结：**URI 标识内部 asset；asset_data 用 kind 标签 + 私有类型擦除持有不可变数据；asset_lease 是可合并的多 URI RAII 需求集合；manager 私有持有 `manager::state`（recipe graph + asset_slot_set + 同一把 state mutex）和 `detail::producer_registry`，用 asset_data 的 shared_ptr 身份做增量更新；desc::recipe 是唯一公开的 recipe 描述类型（params 为 empty/decoded/source 三态类型擦除值，source 在 definition 转换时经 typed decoder 绑定）；recipe graph/definition/load plan 与 load coordinator 全部 detail；load coordinator 只依赖 manager::state（producer 解析与 params 绑定在 manager 完成），实现中直接使用 execution::default_scheduler()，等待队列只存 load_request，admission 时才派生 plan/claims；asset_set 直接维护 uri→asset_data map，并在每次 pin 时复制 snapshot。**

## 1. 目标与范围

- 公开数据模型固定为：manager / asset_data / asset_lease / asset_set / asset_set::snapshot / desc::recipe / producer_base；其他 recipe/load 类型全部 detail。
- manager 私有 `manager::state` 把 recipe graph、asset_slot_set 和一把 `std::shared_mutex` 放在一起，明确 graph 与 slots 同锁；manager 另持有不可变 `detail::producer_registry`。
- manager 的资产观察接口改名为 `asset_contains`、`asset_generation`、`asset_use_count`；`asset_count` 不变。
- `manager::spawn_upsert_recipe` 预构建 `recipe_definition` 并提交 `load_request`；`load_coordinator` 实现 `spawn_load` 队列、`pump` 图校验/claims admission、波前 producer 执行、`on_job_finished` 成功后 graph commit/发布/generation 推进，以及取消与进度。
- 保留现有 manager/asset/recipe graph/load_plan 的纯内存行为；用编译期断言 + 结构测试验证。
- 后续阶段仍未实现：reaping、recipe source/priority/hash and stage、recipe 求值、节点级联删除（`erase_node`）。

## 2. 类型关系

```
manager（公开 facade；producer_registry producers_ + 私有 manager::state state_）
 ├── producer_map_type
 ├── spawn_upsert_recipe(span<const desc::recipe>) -> handle<expected<void, error_code>>
 ├── acquire(uri) / acquire(span) -> tuple<asset_lease, load_handle_type>
 │       同步登记 demand；缺数据目标提交 acquire request，已发布目标直接完成
 ├── get(uri) / get(range, out_generation)
 ├── compute_updates(range) -> manager::updates_diff
 ├── asset_contains / asset_generation / asset_count / asset_use_count
 ├── producers_ : detail::producer_registry（先于 state_ 声明）
 └── state_ : manager::state
        ├── graph : detail::recipe_graph（提交的 recipe DAG）
        ├── slots : detail::asset_slot_set
        │      ├── slots_ : unordered_map<uri, shared_ptr<asset_slot>>
        │      └── atomic<generation_type> generation_
        └── mutex : shared_mutex（同锁 graph + slots；generation 另为 atomic）

detail::asset_slot_set（无内部锁；caller 持 manager::state::mutex）
 ├── find / find_or_create / contains / size / use_count / data_of
 ├── generation()：atomic load
 └── publish / advance_generation：已实现，供 commit 使用

desc::recipe（公开描述；uri/role/optional name→dependency map/producer；kind 从 uri 派生）
 ├── desc::recipe_dependency{uri}（name 是 dependencies 的 key）
 └── desc::producer{id, version, producer_params}
detail::recipe_definition（不可变内部内容；uri/kind/role/命名规范化 deps/producer* + producer_desc）
detail::recipe_graph（内部 node/edge API，无 revision；committed graph 与候选快照共用）
 ├── add_node(uri) / add_node(uri, definition) / contains / find / size / edge_count
 ├── add_dependency(dependent, name, dependency) / remove_dependency(name|uri) / for_each_node
 ├── build_sub_graph / merge_sub_graph：已实现
 └── erase_node：仅声明

detail::load_plan（不可变、move-only；一次 update/reload）
 ├── sub_graph()：完整依赖闭合快照；每个节点都必须有 definition
 ├── dirty_nodes / load_nodes / materialized_inputs（pinned asset_data）
 └── load_order()：dependency-first；整 plan 单 failure domain

detail::load_request（队列 intent；无 claims/图/plan）
 ├── kind : load_request_kind
 ├── definitions（update）
 ├── targets（acquire/reload）
 └── submission_sequence

detail::load_claims（冲突算法已实现；pump admission 使用）
 ├── reads / writes
 └── conflicts_with：已实现

detail::load_job（coordinator 的 active 记录；按 sequence 索引）
 ├── request / plan（shared_ptr<const load_plan>）/ claims / result
 ├── completion（与调用方 handle 共享的 completion state）
 ├── state：running → committing → completed / failed / cancelled
 └── load_result{ values, error }

producer_base（public；URI-agnostic producer；已实现）
 ├── input_declaration_type = tuple<string, kind>
 ├── input_data_type = tuple<string, shared_ptr<asset_data>>
 ├── task_type = stdexec::task<shared_ptr<asset_data>>
 └── validate / execute / load_params(expected<shared_ptr<const void>, error_code>)

detail::producer_registry（已实现；id→unique_ptr<producer_base>）
 └── producer_map_type / producer_params_type / find / validate / load_params / bind_params

detail::load_coordinator（队列/校验/claims admission/波前执行/commit/取消已实现）
 ├── manager::state& state
 ├── pending_ : deque<load_request>（只有 request）
 ├── active_ : map<sequence, load_job>
 ├── spawn_load / pump / on_job_finished
 └── 无 epoch；pump 时派生 plan/claims，成功 commit 时直接 apply sub graph
```

术语对应：原始需求中的 “entry” 在本文中指 asset；旧版 `instance` 类型、`make_instance`、`instance_impl_type(_t)`、`instance::generation()` 与 `no_generation` 已删除，替换为 `asset_data`/`make_asset_data`/`asset_data_impl_type(_t)`（legacy int 元数据 accessor 仍保留）；`asset_scope`、`instance_scope`、`manager::multi_get_result` 以及 `async_load`/`async_update`/`start_load`/`spawn_load` 均已从公开面移除。

`uri` 是 16 字节、trivially copyable 的身份 handle：函数入参与返回**优先按值传递**，不要新增 `const uri&` 参数。仅以下场景保留 `const uri&`：语言要求的复制构造/复制赋值，以及按引用暴露元素的范围/迭代器。

## 3. 逐类型说明

### 3.1 `version.hpp`

| 名称 | 说明 |
| --- | --- |
| `generation_type` | manager 已发布 asset_data 表的 epoch；未来发布路径在写锁内推进 |
| `initial_generation` | 取值为 `0`；manager 发布第一个值之前的值 |

`revision_type` 与 `no_revision` 已删除；recipe 身份（content hash vs revision）仍未决定，recipe node/graph API 不保存任何 revision 或 hash。generation 不再记录在数据上：`asset_data` 没有 generation 字段，manager 只保留表级 epoch。

### 3.2 `asset_data.hpp`（含 `asset_data_impl_type`）

- `asset_data_impl_type<K>` / `asset_data_impl_type_t<K>` 定义在 **asset_data.hpp**（kind.hpp 保持纯 kind 目录）。主模板**没有**默认 `type`：某个 kind 未注册实现类型时，`make_asset_data<K>`/`cast<K>` 直接编译失败。特化由数据类型的拥有方在 `cyberverse::resource` 命名空间内提供。
- `create_kind { manual, recipe }`：`manual` 表示代码直接创建、不会被 recipe 刷新；`recipe` 表示由 recipe 节点创建，并记录该节点的 recipe hash。
- `asset_data`：**final、非多态、无虚函数、不可继承、不可复制/移动**。私有字段为 `kind_`、`create_by_`、`recipe_hash_`（legacy `int` 元数据，不是内容 hash）、`std::shared_ptr<void> impl_`；不提供 `data()` 或任何 `void*` 出口，也不保存 generation。
- `make_asset_data<K>(create_kind, int recipe_hash, asset_data_impl_type_t<K>) -> std::shared_ptr<asset_data>` 是唯一构造入口：把 impl 值 move 进 `std::make_shared<T>`，以 `shared_ptr<void>` 保留正确 deleter，再经 `detail::asset_data_access` 私有 seam 构造 `asset_data`。工厂要求 impl 为可移动对象类型。
- 整数元数据由调用方显式传入：manual 传 `0`，recipe 传非 0 值；工厂绝不自行生成。该关系在 debug 构造中断言。字段名 `recipe_hash` 仅为兼容保留，不承担内容 hash 语义，也不计划引入 hash 类型。
- `cast<K>()`：`kind() == K ? static_cast<asset_data_impl_type_t<K>*>(impl_.get()) : nullptr`；不匹配返回 `nullptr`，**不使用 RTTI**。const 重载返回 const 指针；非 const 重载保留可变访问，但文档要求发布后不要跨视图并发修改。
- 构造断言：`kind != kind::undefined`、impl 非空、recipe hash 与 create_kind 的关系成立。
- 发布身份：同一个已发布值始终是同一个指针，重新发布产生新指针；`compute_updates` 依赖这一点，而不是比较内容或 generation。

### 3.3 `detail/asset_slot.hpp`、`detail/asset_slot_set.hpp` 与 `asset_lease.hpp`

`detail::asset_slot` 与 `detail::asset_slot_set` 是内部类型，umbrella 不直接包含它们：

- `detail::asset_slot`：与 URI 一一对应，保存 `uri`、`shared_ptr<asset_data> data_`（nullptr 表示未加载）与原子 `use_count`。不可复制/移动。`data_` 私有，只有 `asset_slot_set` 能在 manager state 锁内读写；`add_use()`/`remove_use()` 私有，只有 `asset_lease` 调用。
- `detail::asset_slot_set`：持有 `unordered_map<uri, shared_ptr<asset_slot>>` 与 atomic `generation_`。**不持有 mutex**；除 `generation()` 外，调用方必须持有 `manager::state::mutex`。`find_or_create`/`publish`/`advance_generation` 要求 unique lock；`publish` 替换单个 slot 数据（缺失时创建、null 表示卸载），`advance_generation` 每个 commit 批次推进一次表级 epoch。
- manager 不再直接读 `asset_slot::data_`；`detail::asset_slot_set` 是 `asset_slot` 的 friend，并提供 `find`/`data_of`/`use_count`/`size`/`generation`。
- `manager::asset_use_count(uri)` 是公开的只读诊断观察接口：返回该 slot 当前的 lease 需求计数，缺失返回 0；它不登记需求、不创建 slot。
- `asset_lease`：可持有**多个** URI 的 RAII 需求集合，私有字段为 `std::unordered_map<uri, std::shared_ptr<detail::asset_slot>> slots_`。每个唯一 URI 恰有一条需求引用；构造/复制/合并会增加 `use_count`，erase/析构会减少。
- `asset_lease` 公开接口：`is_attached()`、`size()`、`contains(uri)`、`erase(uri)`、`erase(std::span<const uri>)`、`merge(const asset_lease&)`、`merge(asset_lease&&)`。slot 指针完全私有。
- 拷贝/移动语义、copy/move merge、异常保证与之前一致：copy merge 源不变，move merge 消费源；erase/析构只做原子减，不清 `data_`、不从 manager erase。

### 3.4 `detail/recipe_node.hpp` 与 `detail/recipe_graph.hpp`

recipe graph 类型全部在 `detail`，公开头不再包含它们：

- `detail::recipe_node`：graph 私有创建，持有 `uri`、可空的不可变 `shared_ptr<const detail::recipe_definition>` 与两组只读邻接视图：
  - `definition()`：本节点 recipe 的内容；`add_node(uri)` 创建的拓扑节点为 null；
  - `dependencies()`：`name -> recipe_node*` 的只读 map；`dependency(name)` 查询单个输入；`dependents()` 是反向节点集合；
  - 节点不可复制/移动，地址由 `unique_ptr` 保持稳定；本阶段没有节点删除实现。
- 边：有向、带 producer 输入 name、仅连接 `recipe_node`；方向 `dependent -[name]-> dependency`。name 非空且同一 dependent 内唯一；同一 dependent 到同一 dependency 节点只允许一条边。
- `detail::recipe_graph` 已实现：
  - `add_node(uri)`、`add_node(uri, definition)`、`contains`、`find`、`size`、`edge_count`；
  - `add_dependency(dependent, name, dependency)`、`remove_dependency(dependent, name)` 和按 URI 删除的重载：缺失节点、空/重复 name、重复边、自依赖、环拒绝；成功时同步正反邻接并维护 `edge_count`；无 revision/hash；
  - `for_each_node(visitor)`：只读遍历所有节点，供 load_plan 全量校验使用。
- `build_sub_graph(span)` 返回 `std::unique_ptr<recipe_graph>` 依赖闭包；`merge_sub_graph(const recipe_graph&)` 同名覆盖/成环整体拒绝已实现，自合并是 no-op。
- 仅声明、未实现：`erase_node(uri)`/`erase_node(span)` 级联删除。
- 本阶段没有 revision/hash、节点删除实现、拓扑序 API；graph 不做内部同步。

### 3.5 `manager.hpp`（私有嵌套 `state`）

manager 公开 facade 持有：

```cpp
detail::producer_registry producers_; // 先于 state_，保证 producer 指针生命周期
struct state {
  detail::recipe_graph graph;
  detail::asset_slot_set slots;   // 含 atomic generation_
  mutable std::shared_mutex mutex; // 同锁 graph + slots
};
state state_;
```

- `state::mutex` 同时保护 recipe graph 与 asset slot set；`asset_slot_set::generation()` 是 atomic，可无锁读取。
- manager.hpp 因按值持有私有 `producers_`/`state` 而包含 `detail/producer_registry.hpp`、`detail/asset_slot_set.hpp` 与 `detail/recipe_graph.hpp`；这是公开头包含 detail 的显式例外，消费者不得命名 detail 类型。`detail::load_coordinator` 是 friend，只接收 `manager::state&`；producer 解析在 manager 的 `make_recipe_definition()` 中完成。
- 单 `get(uri)`、range `get`、`compute_updates`、`asset_contains`、`asset_count`、`asset_use_count` 取 state shared lock；`acquire` 命中 shared，miss 升级 unique；`asset_generation` 直接 atomic load。
- `acquire` 使用 `state_.slots.find` / `find_or_create` 登记 demand 并读取 `data_of`。已发布目标直接返回 attached success handle；缺数据目标在释放 state lock 后提交一个 acquire request（coordinator admission 会再次获取 state lock）。`manager::load_handle_type` 是 `handle<std::expected<void, std::error_code>>`，plan/producer 错误与取消都通过 expected value 报告。
- `updates_diff`、range get 的语义与之前一致；acquire 的 demand 语义不变，新增按需加载。
- manager 公开 `spawn_upsert_recipe` 用于提交 recipe 更新；不公开 graph 查询/load API，coordinator 由 manager 私有持有。

### 3.6 `asset_set.hpp`（含 `asset_set::snapshot`）

`asset_set` 行为不变，只把构造时的 manager 调用改为 `source.asset_generation()`：

- 私有 `manager*`、`asset_lease`、`uri→asset_data` map、最近 update generation；move-only、非内部同步。
- acquire 调用 manager、merge lease、以 null try_emplace；update 直接传 map 给 `compute_updates` 并原地应用；get 读 map；pin 每次复制 map 创建新 snapshot。
- `snapshot` 不可变、可复制、并发只读安全；`update_result` 字段不变。

### 3.7 `desc/recipe.hpp`

`desc::recipe` 是唯一公开的 recipe 描述类型：`uri`、`desc::recipe_role`、可选 name→dependency 的 `std::optional<std::unordered_map<std::string, desc::recipe_dependency>>`、`desc::producer`；`desc::recipe_dependency` 只保存依赖 URI。`desc::producer` 携带必填 `id`/`version` 和可选的 `desc::producer_params`。输出 kind 不存放在 `desc::recipe` 中，而是在 definition 转换时由 URI 派生。这些类型均已从旧的嵌套结构释放为 `cyberverse::resource::desc` 下的 namespace-level 类型。`desc::producer_params` 用 `shared_ptr<const void>` 做无 RTTI 类型擦除，实际类型由 producer 按 version 校验。params 有三种状态：`empty`、`decoded`（程序化构造的 typed 值）与 `source`（wire adapter 通过 `desc::producer_params::from_source(desc::recipe_format, text)` 原样保存的自包含文本 + 格式标签；空文本归约为 empty）。source 的 format/text 是私有的，只公开 `state()`；typed 解码统一走可选头 `desc/format_decoder.hpp` 的 `desc::params_decoder<T>`。source 只是暂存态，必须在 `manager::make_recipe_definition()` 中经 producer registry 的 `bind_params()` 由 producer 的 `load_params()` 解码后才能构造 `detail::recipe_definition`；definition 构造函数拒绝 source 参数。adapter 只做结构解析与文本暂存，不需要 producer registry。

### 3.7.1 `desc/format_decoder.hpp` 与 `desc/format/`

- `desc::recipe_format`（`desc/format.hpp`）是 append-only enum：`json`、保留 `yaml`/`xml`；`desc/format_error.hpp` 定义 `desc::format_errc`（unsupported_format/invalid_state/syntax_error/type_mismatch/unknown_field/out_of_range/element_count_mismatch）。
- `desc::params_decoder<T>{}.decode(params, value)` 由 `desc::params_decoder_base` 持有格式分派：检查 source 状态，按私有 format 构造 reader，再调用 `decode_value(reader, value)`；未启用的格式走 `default` 返回 `unsupported_format`。primary template 用 Boost.Describe 遍历 public 成员，先拒绝未知字段，再递归解码；缺失字段保留默认值。库内特化覆盖 bool、有符号/无符号整数、float/double、string、vector、map、optional、described enum；producer 可全特化 `desc::params_decoder<T>` 只实现 `decode_value`。
- reader 接口是模板化的 const 值类型（valid/error/is_null/member/for_each_member/for_each_element/as_bool/as_int64/as_uint64/as_double/as_string）；JSON reader 在 `desc/format/json/json_reader.hpp`，解析一次并共享根 `boost::json::value`。decoder 测试使用内存 reader，不依赖 Boost.JSON。
- `desc/format/recipe_import.hpp/.cpp` 是无 Boost 的共享 import 层：`desc::recipe_errc`、`desc::recipe_diagnostic{code, source, path, message}`、`desc::recipe_import_result = expected<vector<desc::recipe>, vector<desc::recipe_diagnostic>>`。`desc/format/json/recipe_json.hpp/.cpp` 提供 `desc::parse_recipe_json(string/istream)` 与 `desc::parse_recipe_json_file(path)`；schema 为 `schema:1` + `recipes[]`；Boost.JSON 内置 described-class 解码要求 recipe 的 `uri`/role/producer、producer 的 `id`/version、dependency 的 `uri` 存在；recipe `dependencies` 与 producer `params` 可缺省并解码为 `nullopt`。`producer_params` 使用自定义 tag_invoke 保存原始 JSON 片段。解码不做 recipe 语义校验：非法 URI、空依赖名、重复依赖 URI、自依赖、重复 recipe URI、producer 查找与参数解码都在 `desc::recipe` → `detail::recipe_definition` 转换（manager）中处理。限制：16 MiB、4096 recipes、JSON 深度 64。未知字段忽略；Boost.JSON 对重复 key 取最后一个值，重复 key 拒绝尚未实现（TODO）。
- JSON recipe 元数据在可选头 `desc/format/json/described_recipe.hpp`（Boost.Describe）中声明，通用 tag_invoke codec 在 `desc/format/json/described_json.hpp`；`producer_params` 使用自定义 `tag_invoke` 保留原始 JSON 片段。两者都只在 JSON target 中编译。
- 构建边界：核心 target 不链接 Boost；`CYBERVERSE_RESOURCE_WITH_FORMAT_DECODER`（默认 ON）提供 header-only `cyberverse::resource::format_decoder`（Boost.Describe）；`CYBERVERSE_RESOURCE_WITH_JSON`（默认 ON）提供 `cyberverse::resource::format_json`/`recipe_json`（Boost.JSON）。include `desc/format_decoder.hpp` 的 producer 必须链接 `format_decoder` 和所有已启用格式 target。

`detail::recipe_graph` 同时表示 committed graph 与候选快照（`unique_ptr<const recipe_graph>`）；external 依赖/`validate()`/`external_dependency_count()` 已删除。`build_sub_graph` 返回 owned graph，`merge_sub_graph` 已实现；节点删除（`erase_node`）仍只有声明。

### 3.8 `detail/recipe_definition.hpp`、`detail/load_plan.hpp` 与 load coordinator

`detail::recipe_definition`：

- 嵌套 `dependency_type{name, uri}`；字段 `uri`、显式 `kind`、`desc::recipe_role`、命名依赖列表、非拥有 `producer_base*`、`desc::producer producer_desc`。构造参数顺序为 dependencies、producer、producer_desc；`producer` 必须非空。`producer()` 返回实现指针，`producer_desc()` 返回 id/version/params。producer 所有者必须比 definition/graph/load plan 活得久。构造要求 kind 有效且匹配 target URI；依赖 name 非空唯一、URI 唯一，按 exact URI 文本排序；重复项抛 `std::invalid_argument` 而不是静默去重。
- 无 source/priority/hash/fingerprint；节点和 load plan 通过 `shared_ptr<const recipe_definition>` 共享；definition 可拷贝（params 共享）。
- `manager::spawn_upsert_recipe` 通过私有 `make_recipe_definition` 将 `desc::recipe` 转换为 definition；预构建错误写回 handle 的 `unexpected(error_code)`，definition 构造异常和 producer `validate()` 异常不在转换函数内捕获，直接向调用方传播。

`detail::load_plan`：

- 持有 `unique_ptr<const detail::recipe_graph>` 完整依赖闭合快照 + pinned `materialized_inputs` + dirty/load 集合 + dependency-first order。
- **每个子图节点都必须有非空 definition**（update commit 直接 apply 整个 sub graph；update/acquire 执行都需要完整 definition）；构造校验 definition URI、output kind、producer id、命名依赖与节点邻接、input 覆盖、order。
- 非法 plan 抛 `std::invalid_argument`；整 plan 单 failure domain；`detail/load_plan_build` 的 update builder（`build_load_plan`）、acquire builder（`build_acquire_plan`）、波前 loader（`detail/load_executor`）与 success-gated commit 已实现。acquire plan 的 `dirty_nodes` 只含缺失目标，不沿反向边扩展 dependents；已发布目标被跳过。

load API（coordinator 已接入 manager；claims admission、波前执行、取消与进度已接入）：

- `load_request`：`kind`（update/reload/acquire）、update `definitions`、acquire/reload `targets`、`submission_sequence`；不含 claims/图/plan，队列只存它。`reload` 仍返回 `operation_not_supported`。
- `load_claims`：`reads` + `writes`；`conflicts_with` 已实现；`pump()` 为每个候选 plan 派生 claims，与任一 active job 冲突的 request 保持 pending，多个不冲突 job 可同时运行。
- `load_job`/`load_result`：coordinator 的 active 记录，按 submission sequence 索引，持有 request、共享的不可变 plan 快照（`shared_ptr<const load_plan>`）、claims、终态 `load_result`、与调用方 handle 共享的 completion state，以及 `load_job_state`。`on_job_finished()` 先把执行结果写入 `job.result`，再推进 `running → committing → completed/failed/cancelled`，并以 job 为提交源；job 不保存 handle（typed handle 返回给调用方）。queue 不存 job。
- `load_coordinator`：绑定私有 `manager::state&`（producer 解析与 source params 绑定已在 manager 的 `make_recipe_definition()` 完成，coordinator 不需要 registry）；通过 `execution::default_scheduler()` 的 `make_scope()` 惰性创建**一个** `execution::task_scope` 提交所有 job（scheduler 未初始化时 `make_scope()` 抛 `std::system_error(not_initialized)`，coordinator 捕获并转回错误码），不保存/注入 scheduler 本身（scope 持有 pool 句柄）。`spawn_load()` 入队后自动 `pump()`；`pump()` 在 state shared lock 下按 kind 派生 plan（update：重复 target/缺失依赖/环；acquire：缺失 target 及其前向闭包）、派生 claims，并 admission 所有不冲突 request；update 依赖或 acquire target 仍可能由 pending/active update 提供的 request 继续 deferred。每个 active job 通过 `task_scope::submit()` 进入 coordinator 的 scope（持 coordinator mutex 完成 admission 与 spawn，避免与 scope close 交错），job body 在同一个 pool 上异步执行 `detail::async_evaluate_plan`（其参数改为 `execution::pool_scheduler`）；完成后 `on_job_finished()` 在 state unique lock 下提交：update 合并 plan subgraph，acquire 只发布 values（不重复 merge 已提交的 graph）；两者成功后发布并推进 generation，失败不改 state。`on_job_finished()` 为 `noexcept`，commit 期间的分配失败与 stopped job 通过 handle 报错。取消使用观察者 state 的 stop token，转发到执行波次：`handle::cancel()` 协作取消在飞 producer 并阻止后续波启动。析构时对每个 active job 请求 stop、close scope 并 join 全部在飞 job（阻塞）。`scheduler::close()` 现在会先取消/关闭/join 全部子 scope 再销毁 pool，因此 manager 可以在 scheduler 之后析构（但两者不得并发析构）。coordinator mutex 外层、state mutex 内层；job spawn 持 coordinator mutex，completion 回调只在锁释放后重入。
- `load_executor`：波前执行器。`build_execution_layout(plan)` 为每个 load node 计算 `1 + max(依赖深度)` 的 depth 并按 depth 分波；load 集之外的依赖必须是 materialized input。`async_evaluate_plan` 逐波用 `execution::async_when_all(std::vector<task<void>>)` 并发执行同一波节点，波屏障保证下一波能读到完整结果槽位；结果存放在按 `load_order()` 下标的数组而非并发修改的 map。整条 task 是单一原子失败域：首个 producer 失败会停止当前波、等待兄弟 join、不启动后续波；波前取消返回 `operation_canceled`；不 commit、不 publish、不推进 generation。进度按波通过可选回调上报。
- `producer_base`（public `producer_base.hpp`）：URI-agnostic producer 接口；嵌套 `input_declaration_type = tuple<string, kind>`、`input_data_type = tuple<string, shared_ptr<asset_data>>`、`task_type = stdexec::task<shared_ptr<asset_data>>`。`validate(version, params, declarations)` 在 admission 阶段检查版本/参数/输入声明；`execute(version, params, inputs)` 返回 task；`load_params(version, const params_type&)` 只在 params 为 source 时被调用，返回 `std::expected<std::shared_ptr<const void>, std::error_code>`（成功且为 null 表示无参数，可预期失败返回 `unexpected(error_code)`；抛异常视为实现缺陷，由 registry 兜底为 `invalid_argument`）。producer 通过 `desc::params_decoder<T>` 解码，不接触 Boost.JSON/YAML 类型。producer 不接收 URI，也不接收 scheduler。
- `producer_registry`：已实现的不可变 `producer_map_type`（id→`unique_ptr<producer_base>`）查找表，提供 `producer_params_type` 别名、`load_params()` 转发和 `bind_params()`（对已解析 producer 的 source declaration 解码，不重复查找，producer 的 `error_code` 原样透传）；`find()` 返回非 const `producer_base*`，供 import 层写入 definition；无注册 API。

## 4. 建议使用时序

```
// acquire：同步登记 demand；缺数据目标提交 acquire request 并返回 typed handle
auto [lease, load] = manager.acquire(uri);
auto [batch_lease, batch_load] = manager.acquire(uris);
lease.merge(std::move(batch_lease));          // 合并需求集
auto demand = manager.asset_use_count(uri);         // 诊断：当前 lease 数
if (load.wait()) {                            // 已发布目标立即成功
  const std::expected<void, std::error_code>& outcome = load.value();
}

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

// 后台 load 由 coordinator 执行；update 与 acquire 的成功 commit 都会发布并推进 generation。
```

## 5. 并发、锁与生命周期

| 对象 | 同步方式 | 说明 |
| --- | --- | --- |
| `manager::state::graph`、`manager::state::slots`、`detail::asset_slot::data_` | `manager::state::mutex` | `get` (single/range)、`compute_updates`、`asset_contains`、`asset_count`、`asset_use_count` shared；`acquire` 命中 shared、miss/创建 unique；未来发布/回收 unique |
| `detail::asset_slot::use_count` | atomic | lease 的构造/复制/移动/erase/析构无锁递减；回收判定在 unique lock 内做 |
| `detail::asset_slot_set::generation_` | atomic | `asset_generation` acquire load；发布在 state unique lock 内推进 epoch 并替换 slot 的 `data_` |
| `asset_data` | 不可变（构造后） | 并发 const 访问安全；非 const `cast` 的可变访问需外部同步 |
| `detail::recipe_graph` | 无内部同步 | 由 `manager::state::mutex` 在 manager/coordinator 路径下串行；manager 不公开访问 |
| `asset_lease` | 无内部同步 | map 操作需单线程或外部串行化；计数是原子 |
| `asset_set` | 无内部同步 | 单线程或外部串行化；map/lease/asset_set::snapshot 均由它持有 |
| `asset_set::snapshot` | 不可变 | pin 后不再修改；可复制、并发只读安全 |
| 后台 load | scheduler pool + coordinator task_scope | acquire 在调用线程登记 demand/派生 plan；producer 执行在 pool；handle 通过 expected value 报告错误/取消 |

生命周期硬约束：

1. manager 必须比 `asset_set` 和所有 acquire 调用活得久；lease 通过 shared_ptr 可在 manager 销毁后继续存活并安全析构。
2. slot 由 shared_ptr 共享持有，地址由堆保证稳定；lease 在其生命周期内始终能安全访问 slot。
3. `get()` / `pin()` 返回的 `shared_ptr<asset_data>` 与 asset_set::snapshot 让旧版本数据在调用方持有期间继续存活。
4. 每个 `make_asset_data` 产出的对象身份唯一；其发布 epoch 属于 `detail::asset_slot_set` 的 generation，不记录在数据上，旧值由 shared_ptr 最后一个持有者释放。

## 6. 不变量

1. `asset_data::kind()` 非 `undefined`，且与 impl 的实际类型对应；`cast<K>` 依赖该一致性。
2. `create_by == create_kind::recipe` ⇔ legacy `recipe_hash != 0`（不是内容 hash）。
3. `recipe_graph` 的依赖关系是 DAG：`add_dependency` 不会产生环；每条边同时存在于 `dependent.dependencies()` 与 `dependency.dependents()`，`edge_count()` 等于所有 `dependencies().size()` 之和。
4. 每个 `asset_set::snapshot` 的键集合 == pin 时 `asset_set` 的 map 键集合；其 generation 是最近一次 update 记录的 generation。
5. lease 存活 ⇒ 对应 slot 的 `use_count >= 1`；`use_count == 0` 是回收的必要条件。
6. 单个 `asset_lease` 内每个 uri 至多一条需求引用；`manager::acquire(span)` 的 lease 大小等于输入中唯一 uri 数（≤ 输入条数）。
7. `manager::get(range, out_generation)` 的 map 条数等于输入 range 中唯一 uri 数；缺失/未加载为 null；generation 与值在同一 shared lock 内取得。
8. `manager::asset_use_count(uri)` 等于当前所有 lease 中该 uri 的条目数；slot 不存在时为 0。
9. `manager::compute_updates(held)` 中 `updated` 的键恰为“held 指针 ≠ current 指针”的 URI；null 与 null 视为相等，当前无数据时值为 null；`generation` 与这些值在同一 shared lock 内取得。
10. `asset_set` 的 map 键集只增不减（acquire 只插入，update 不清键）；`loaded_count + missing_count == acquired_count`。
11. manager 的 `asset_generation()` 单调递增；发布后任何新 asset_data 的指针与旧指针不同，旧指针值由 shared_ptr 持有者继续使用。
12. recipe graph 节点在其所在 graph 生命周期内地址稳定；本阶段没有节点删除实现，因此邻接指针始终有效。graph/sub_graph 不做内部同步。
13. `recipe_definition::dependencies()` 按 exact URI 文本排序且无重复；definition 的 target/依赖有效，依赖不等于 target。
14. `load_plan` 的 dirty ⊆ load ⊆ sub graph；load order 恰好是 load 集合的 dependency-first 顺序；**每个子图节点**都有 definition 且 URI/producer id/依赖集合与节点邻接一致；每个 load 节点的依赖要么是更早的 load 节点，要么有非空 materialized input。整个 plan 是一个 all-or-none failure domain。

## 7. 设计审查

### 7.1 可行性

- 全部头文件在 C++23 下编译通过（AppleClang，无告警）；每个头文件可单独包含。
- `asset_data` 是 final、非多态、无虚析构、不可复制/移动；工厂 + 私有 seam 的创建路径已验证。
- `detail::asset_slot`、`asset_slot_set`、私有 `manager::state` 只由 manager 和 friend coordinator 使用；umbrella 不直接暴露它们。manager.hpp 因按值持有私有 state 而包含 detail/asset_slot_set.hpp 与 detail/recipe_graph.hpp，是显式例外。
- manager inline `get`/`compute_updates` 通过 `state_.slots` 读取 slot 数据，不再需要 `latest_data_of` seam。
- `asset_lease` 的 `unordered_map<uri, shared_ptr<detail::asset_slot>>` 仍只依赖 shared_ptr 与 uri。
- `compute_updates` 直接接受调用方的 `unordered_map<uri, shared_ptr<asset_data>>`，`asset_set` 无需构造 transform view；测试覆盖了 map 直接传参与 pair 序列两种形态。
- recipe graph 的正反邻接始终对称，`edge_count()` 与所有 `dependencies().size()` 之和一致；重复边/自依赖/直接与间接环均被拒绝且不改变邻接或边数。
- 不依赖 RTTI：`cyberverse_resource_rtti_free_probe` OBJECT 目标以 `-fno-rtti` 编译包含伞形头、工厂、cast 与 manager 的 TU。
- recipe graph/node/definition/load_plan 全部在 detail；public umbrella 不再包含它们。manager.hpp 包含 `detail/asset_slot_set.hpp` 与 `detail/recipe_graph.hpp` 是唯一公开头 detail 例外。
- `desc::recipe` 保持 aggregate/纯值字段；`detail::recipe_definition` 的依赖规范化、`detail::recipe_node` 的 definition payload、`detail::load_plan` 的全节点 definition 校验均经测试覆盖；erase/build/merge 仅做 `decltype` 签名断言，不 odr-use。
- manager 的 `asset_contains`/`asset_generation`/`asset_use_count`、asset_slot_set 与 `spawn_upsert_recipe` 均有编译期签名断言；coordinator 队列/校验路径已有运行时用例。
- `/tmp` 下全部 ctest 通过（当前 72 个 ctest 用例，其中 34 个数据模型用例、17 个执行器用例，以及 RTTI-free 探针与 URI 层用例）。

### 7.2 相对原始需求的 API 增补 / 变更

| 项 | 原因 |
| --- | --- |
| `version.hpp` 的 `generation_type` 与 0 常量 | manager/asset_set::snapshot 需要具名发布 epoch；`revision_type`/`no_revision`/`no_generation` 均已删除 |
| `create_kind` + `to_string` | 记录 asset_data 来源，便于诊断 |
| `asset_data` 的 `recipe_hash` 字段 + `recipe_hash()` | legacy int 元数据；不是内容身份，0 表示 manual |
| `asset_slot` 移入 `detail/asset_slot.hpp` 并改名为 `detail::asset_slot` | slot 不是公开类型 |
| `detail::asset_slot_set` + `manager::state`（私有嵌套） | graph 与 slots 同一把 state mutex；manager 只做转发；coordinator 通过 friend 访问私有 state |
| `asset_lease` 改为多 URI 需求集合 | 一次 acquire 可返回多个 uri；merge 支持增量需求 |
| `merge(asset_lease&&)` 消费源、释放重复项 | move 语义完整：源结束后为空，避免调用方误以为仍持有重复需求 |
| `manager::acquire` 返回 `tuple<asset_lease, handle>` | 需求登记与后台加载观测合并为一次调用 |
| 删除 `async_load` / `async_update` / `start_load` / `spawn_load` | acquire 自带 load handle；不再暴露多套加载入口 |
| `manager::get(range, out_generation)` 返回 map | 删除 `multi_get_result`，调用方按需取 generation |
| `manager::compute_updates` + `updates_diff` | 用 `shared_ptr<asset_data>` 指针身份做增量更新，零拷贝遍历调用方 map |
| `asset_set` 直接持 map + 每次 pin 复制 asset_set::snapshot | update 原地更新；pin 提供独立一致视图；避免长期持有 asset_set::snapshot 的写时复制歧义 |
| `asset_set::update_result` 字段重命名 | `updated` 表示是否有变更；`_count` 与 `acquired_count` 表达实际语义 |
| `detail::recipe_graph` | recipe graph/node 全部内部化；单一 graph 类型同时承担 committed graph 与候选快照；保留节点/边 API |
| URI 级 `add_dependency`/`remove_dependency` + `size`/`edge_count` | 调用方不需要持有 node 指针；环检测与对称邻接维护保留，去掉 revision bump |
| `build_sub_graph`/`merge_sub_graph` 已实现；`erase_node` 仍只有声明 | 依赖闭包提取、同名覆盖/成环拒绝已实现；级联删除留到下一阶段 |
| detail `recipe_definition` + node definition payload | `desc::recipe` 是唯一公开 recipe 描述类型；graph 节点需要不可变、已解析、kind/命名依赖规范化的内容，才能被 load plan 快照和执行 |
| detail `load_plan` | 固定一次 update/reload 的自包含快照；所有节点带 definition，使 commit 可直接 apply 整个 sub graph |
| manager 方法 `asset_contains`/`asset_generation`/`asset_use_count` | 与 asset_count 的 asset_ 前缀一致；旧名已移除 |

### 7.3 缺口与风险（下一阶段处理）

- **F1 acquire 加载已接入**：`manager::acquire` 只对缺数据目标提交 acquire request，返回 typed handle；已发布目标直接返回 attached success handle；未知 recipe、scheduler 未初始化、取消都通过 expected value 报告。空 batch 返回 unattached handle。
- **F2 发布来自 update/acquire commit**：`asset_slot_set::publish`/`advance_generation` 由 coordinator commit 调用；update 与 acquire 的成功提交都会发布，`get`/`compute_updates` 能看到结果。
- **F3 asset_set::update 的 null 分支**：diff 中的 null 会清空值但保留键；由于 manager 不发布/卸载，当前无法在真实 manager 上触发该分支，只有 compute_updates 的单测覆盖。
- **F4 compute_updates 输入约定**：调用方负责 URI 唯一；重复项由结果 map 去重，且不同 held 指针的重复项结果取决于遍历顺序。
- **F5 异常保证**：asset_set::update 逐个 `insert_or_assign`，分配失败时 map 可能部分更新、generation_ 不推进；只提供基本保证。
- **F6 pin 成本**：每次 pin 复制整张 map（O(n) 节点分配 + shared_ptr 计数）；调用方应按帧/使用边界 pin，而不是每 URI pin。
- **F7 acquire 分配成本**：批量 acquire 为每个唯一 uri 分配 lease 节点；超大 N 需要 profile，必要时加同步分块 API。
- **F8 回收仍无入口**：lease 析构/erase 只做原子减；slot/asset_data 的释放留给未来 manager update pass。
- **F9 指针身份 diff 的全局 epoch**：asset_set 仍记录 manager 表级 generation；diff 本身只看 URI 对应值，未来可再加 per-asset 版本/变更集优化。
- **F10 发布路径已可测**：upsert commit 会发布 asset_data 并推进 generation；测试覆盖了发布值、generation 与失败不提交，卸载路径仍未实现。
- **F11 recipe 求值链路已接通**：coordinator 校验并提交 recipe graph 更新；`detail::load_plan_build` 从图与 request 构建 plan，`detail::load_executor` 按依赖深度波前执行 producer；节点删除仍只有声明。
- **F13 图变更成本**：`add_dependency` 的环检测是 O(V+E)，边增删本身是摊还 O(1)；`build_sub_graph`/`merge_sub_graph` 已实现（merge 先整体预检再 apply，apply 阶段只提供 basic guarantee）；`erase_node` 实现时需要明确遍历与异常保证成本。
- **F14 仅声明 API 不可调用**：`erase_node` 目前只有声明没有定义；若被调用会产生链接错误，测试只用 `decltype` 固定签名。`build_sub_graph`/`merge_sub_graph` 已实现并有运行时用例。
- **F15 失败面**：不扩展 `errc`；失败经 handle 的 `status() == handle_status::error`/`update_result` 表达，错误类型下一阶段再定。
- **F16 recipe 输入链路部分完成**：`spawn_upsert_recipe` 已实现 URI/依赖/producer 解析与单 `error_code`，coordinator 负责最终图校验；JSON adapter 与 Boost.Describe 结构化解码已实现，仍缺 `recipe_source`/priority/cache/weight/declaration_path、schema/canonicalization、source update 与 stage。
- **F17 recipe 身份**：已决定不实现 recipe hash；recipe_node/graph 不保存 revision 或 hash，`asset_data::recipe_hash()` 仅作为 legacy int 元数据保留。
- **F18 单一 graph 类型**：已合并原 `recipe_graph`/`recipe_sub_graph`/`recipe_graph_base`；候选快照由 `unique_ptr<const recipe_graph>` 表达，不再有子图特有类型。`build_sub_graph` 返回 owned graph，`merge_sub_graph` 支持自合并 no-op；`erase_node` 仍未实现。
- **F19 load plan 的 builder/loader/commit 已接入**：`load_plan` 由 `detail::load_plan_build` 从图与 request 派生；`detail::load_executor` 按依赖深度分波并并发执行；coordinator 负责提交与成功门控；commit 回滚仍未实现。
- **F20 单失败域限制**：当前整个 load plan 是一个 all-or-none failure domain；多 load_closure/独立失败域以及共享 produced intermediate 节点的失败/提交语义尚未设计，见 [todo.md](todo.md)。
- **F21 load API 已接入**：`load_coordinator` 已接入 manager 并实现队列/update+acquire plan 派生/claims admission/波前执行/取消/进度/成功提交；`load_claims::conflicts_with`/`derive_load_claims` 用于 admission；producer 执行由 `detail::load_executor` 承担，`asset_slot_set::publish`/`advance_generation` 由 update/acquire commit 使用；`manager::acquire` 已接入按需加载。

## 8. 本阶段的实现边界

实现布局：按成员复杂度决定放哪里，而不是按类一刀切——默认特殊成员、平凡构造、单行访问器/观察者内联在头文件；带锁切换、分配、去重、多步状态或异步入口的实现放在对应 `.cpp`（manager 的 acquire/observation 入口在 `manager.cpp`，slot 存储在 `detail/asset_slot_set.cpp`，lease 在 `asset_lease.cpp`，asset_set 在 `asset_set.cpp`，graph 维护在 `detail/recipe_graph.cpp`，recipe definition 在 `detail/recipe_definition.cpp`，load plan 在 `detail/load_plan.cpp`）。范围 `get`/`compute_updates` 模板定义在 `manager.hpp`，直接访问 `state_.slots`；不再有 `latest_data_of` seam。manager.hpp 因按值持有 `detail::producer_registry` 与私有 `manager::state` 而包含 detail，是唯一的公开头 detail 例外。resource 是编译型静态库，不是 header-only 库。

已实现（纯机械语义）：

- `asset_data` 工厂/cast/create_kind；`asset_lease` 需求计数与合并。
- `manager::state` + `detail::asset_slot_set`：graph/slots 同一把 state mutex；slot 查找/创建/计数/generation；manager 转发。
- manager：`get`、range `get`、`compute_updates` + `updates_diff`、`asset_contains`、`asset_generation`、`asset_count`、`asset_use_count`、同步 `acquire`（按需提交 acquire request，返回 typed handle）、`spawn_upsert_recipe`、manager-owned producer_registry 与 load_coordinator。
- `detail::recipe_graph`：节点查询、带 name 的 DAG 边、`size`/`edge_count`、`for_each_node`、环/自依赖/重复 name/重复边拒绝；无 revision/hash。
- `desc::recipe`：公开描述、optional dependency map、producer/params 类型；输出 kind 由 URI 派生；`detail::recipe_definition`：不可变内容、kind、命名依赖排序/唯一性校验、node definition payload。
- `detail::load_plan`：完整子图快照、pinned 输入、dirty/load、order、全节点 definition 校验。
- 仅声明（未实现）：`erase_node`。`build_sub_graph`/`merge_sub_graph`、`asset_slot_set::publish`/`advance_generation`、claim admission、plan builder 与波前 producer 执行已实现。
- `asset_set`：私有 lease + map + generation；acquire/update/get/pin 行为不变，构造改用 `asset_generation`。

占位/未接入：

- reload 请求（仍 `operation_not_supported`）、stage/import（提交 definitions 但不执行）、stage 后由 acquire 触发的显式加载。
- asset_data 回收、recipe source/priority/hash and stage、recipe 载荷/求值。
- 多 failure domain 与 commit 回滚（当前整 plan 单失败域、失败不 commit）。
- 增量拓扑/流式加载、图级 sender 组合、并发上限与优先级。

## 9. 下一阶段待决问题

1. acquire 加载已实现（scheduler/task、typed handle、取消/失败映射）；仍待 stage/unload 落地后补 manager 层 acquire 真正执行 producer 的端到端用例，并评估 acquire 在调用线程派生 plan 的成本。
2. unload（`publish(null)`）路径的发布时机、generation 语义与测试尚未定义；upsert commit 的发布时机、generation 推进顺序与 slot 替换顺序已实现。
3. asset_set 是否需要在 update 前后维护增量 loaded/missing 计数以提供 O(changed) 统计，而不是每次 O(n) 遍历。
4. pin 的复制成本是否可接受，是否需要双缓冲/共享 map 的写时复制快照替代“每次复制”。
5. compute_updates 是否需要 removed 列表或 per-URI 变更原因，当前以 null 值表达清空。
6. 需求集 release/replace：`asset_lease::erase` 已提供底层能力，asset_set 是否需要公开缩小需求的 API。
7. 大批量 acquire 的基准与同步分块 API 是否需要。
8. producer 的热注册/替换与 recipe 热重载路径尚未定义；当前 producer 在 manager 构造时一次性注入，`validate`/`execute` 由求值链路调用，`load_params` 由 `producer_registry::bind_params()` 在 definition 转换时调用。
9. `erase_node` 的级联删除如何批量清理邻接；`merge_sub_graph` 在预检通过后的 apply 阶段遇到 `bad_alloc` 时如何保证 all-or-none（见 commit `TODO(transaction)`）。
10. 专用 recipe hash 类型的 canonicalization、长度与碰撞校验如何替换当前的 int 占位。
11. render-core 从旧 `binding/ref/uri_registry` 迁移到 `asset_data_impl_type` + manager/asset_set 方案。
12. `desc::recipe` 的 source/priority/cache/weight/declaration_path 字段和 wire schema 如何扩展；JSON adapter 放在哪个独立 target。
13. recipe 身份最终使用 recipe hash 还是重新引入 revision；当前 recipe node/graph 不保存任何身份版本。
14. 候选子图如何从 detail graph + `desc::recipe` 构建，是否需要 status/diagnostics/affected_uris 等 stage 信息。
15. reload 请求的 plan/claims 派生（当前 coordinator 统一返回 `operation_not_supported`）；update 的派生、pending 顺序、stdexec 任务构造与 `on_job_finished` 回调已实现。
16. commit 直接 `merge_sub_graph` + `publish` + `advance_generation` 的异常保证；merge 与 publish 的部分变更目前无法回滚，见 `TODO(transaction)`。
17. load plan 是否/何时拆成多个 load_closure/失败域；共享 produced intermediate 节点的失败传播与提交归属如何定义。
18. producer 的热注册/替换如何发布；当前 registry 由 manager 构造时一次性注入且不可变，`validate`/`execute`/`load_params`（bind_params）已实现。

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

- 编译期契约：`static_assert` 钉住 asset_data 非多态/final/工厂/cast/无 generation 访问器、`asset_data_impl_type`、manager acquire tuple、range get 返回 map、`compute_updates` 接受 pair 序列与调用方 map、`updates_diff` 形状、旧 `multi_get_result`/async load 入口/manager 旧名不存在、asset_set 的 acquire/update/get/pin 形状、detail recipe 依赖视图/边 API、desc::recipe aggregate/字段类型与 params 三态/`from_source`、detail recipe_definition/accessor、node definition payload、detail recipe_graph 不可拷贝/移动与 build/merge 形状、detail load_plan move-only/accessor、erase/build/merge `decltype`、asset_slot_set/load_request/claims/job/coordinator/producer_registry（含 `bind_params`）的 `decltype` 契约、asset_set::snapshot 可复制、lease 不暴露 `get()`。
- 运行时结构：lease 需求计数、manager acquire tuple、range get generation、compute_updates、asset_set acquire/update/pin、detail recipe DAG（节点去重、边拒绝、边删除与正反邻接）、desc::recipe required/optional 字段与 source/decoded params、detail recipe_definition 排序去重与 source 参数拒绝、node definition 挂载/替换、detail load_plan 合法/非法构造、detail recipe_graph 自合并 no-op、`bind_params` 的透传/解码/错误码/异常兜底、manager 端到端 source params 解码，以及 `build_acquire_plan` 的闭包/materialization/已发布跳过/未知目标与 manager acquire 的 no-op/unknown/deferred/cancel 路径。
- 格式层：`format_decoder_test.cpp` 覆盖 Describe 聚合/标量/容器/optional/enum、缺失字段默认值、未知字段/类型/范围/枚举错误、自定义 `desc::params_decoder<T>` 特化、source 分派以及 JSON 关闭时的 `unsupported_format`；`recipe_json_test.cpp` 覆盖 string/stream/file、结构化解码/编码往返、optional dependencies/params、未知字段/重复 key 行为、required-field/type/schema 错误和 file I/O 诊断；URI/依赖等语义校验由 manager/model 测试覆盖。
- 公开面串联（`test/resource_flow_test.cpp`）：用真实 JSON config（`recipe_json` 解析）+ fake script/binary producers（`params_decoder<T>`）覆盖 config upsert 后 acquire 复用、acquire-first（首次 unknown 失败、upsert 后成功）、in-flight update 下的 deferred acquire、asset_set 跟踪/pin、以及 params 解码失败在入队前报错。
- 测试只对仍只有声明的 `erase_node` 做 `decltype` 断言、不 odr-use；coordinator/plan/producer API 有编译期断言与运行时用例。
- RTTI 探针：`cyberverse_resource_rtti_free_probe` 以 `-fno-rtti` 编译公共头（OBJECT 目标，不链接）。
