# 资产模型设计

> 模块：资产模型（`asset_data`、`version`、`asset_slot`/`asset_slot_set`、`asset_lease`、`asset_set`/`snapshot`）
>
> 实现现状见 [asset-module.md](asset-module.md)；剩余工作见 [asset-todo.md](asset-todo.md)；总体设计见 [overall-design.md](overall-design.md)。

## 1. 目标与范围

资产模型回答四个问题：

1. **值是什么**：一个已发布的资源值是不可变的 `asset_data`，用 `kind` 标签标识具体类型。
2. **谁需要它**：`asset_lease` 用 RAII 表达“我要求这些 URI 保持加载”，需求计数驱动未来的回收。
3. **值发布在哪里**：`asset_slot` 是 URI 对应的逻辑槽位，`asset_slot_set` 是 manager 私有的发布表，并维护一个表级 generation。
4. **调用方如何观察**：manager 的 `get`/`compute_updates` 读发布表；`asset_set` 跟踪一组 URI，`pin()` 产出不可变快照。

设计边界：

- **不做**资源创建/解码：`asset_data` 只是已构造值的包装；具体类型由拥有该 kind 的模块提供 `asset_data_impl_type<K>` 特化。
- **不做**加载调度：lease 只登记需求；真正加载由 [load 模块](load-design.md) 和 manager 协调。
- **不做**回收（本阶段）：lease 析构只减需求；data/slot 回收留给未来 reaping pass。
- **不做**跨进程/持久化：所有状态都是进程内内存对象。

## 2. 类型关系

```
asset_data（公开，final，不可复制/移动，构造后不可变）
 ├─ kind_          : resource::kind
 ├─ create_by_     : create_kind{manual, recipe}
 └─ impl_          : shared_ptr<void>（私有类型擦除；只经 cast<K> 访问）

asset_data_impl_type<K>（公开模板，主模板无 type）
 └─ asset_data_impl_type_t<K> = asset_data_impl_type<K>::type
     ↑ 由拥有该 kind 数据类型的模块在 cyberverse::resource 内特化

detail::asset_slot（内部，一一对应 URI）
 ├─ uri_       : uri
 ├─ data_      : shared_ptr<asset_data>（null = 未加载；只在 state lock 内读写）
 └─ use_count_ : atomic<size_t>（lease 需求计数）

detail::asset_slot_set（内部，manager::state 成员）
 ├─ slots_      : unordered_map<uri, shared_ptr<asset_slot>>
 └─ generation_ : atomic<generation_type>

asset_lease（公开，多 URI RAII 需求集合）
 └─ slots_ : unordered_map<uri, shared_ptr<detail::asset_slot>>

asset_set（公开，move-only）
 ├─ source_     : manager*
 ├─ leases_     : asset_lease
 ├─ data_       : unordered_map<uri, shared_ptr<asset_data>>（null = 未加载）
 └─ generation_ : 最近一次 update 观察到的 generation
     └─ snapshot（不可变视图，shared_ptr<const data_map> + generation）
```

`asset_slot_set` 没有自己的 mutex：它由 `manager::state::mutex` 保护；只有 `generation()` 是原子读。

## 3. `asset_data`：不可变值

设计目标：

- **身份稳定**：同一已发布值始终是同一个 `shared_ptr<asset_data>`；重新发布产生新指针。`compute_updates` 依赖指针身份，而不是内容比较或 per-value generation。
- **类型安全且无 RTTI**：`cast<K>()` 只比较 `kind()` 与 `K`，再 `static_cast`；不匹配返回 `nullptr`。
- **不可继承、不可多态**：`asset_data` 是 `final`，无虚函数、无虚析构；不能复制或移动，只能通过 `shared_ptr` 持有。
- **无裸指针出口**：私有 `shared_ptr<void> impl_` 只有 `cast<K>()` 能访问；没有 `data()`/`void*` API。

创建契约：

```cpp
make_asset_data<K>(create_kind create_by, asset_data_impl_type_t<K> impl)
    -> std::shared_ptr<asset_data>
```

- 唯一创建入口；把 `impl` move 进 `std::make_shared<T>`，以 `shared_ptr<void>` 保留正确 deleter，再经 `detail::asset_data_access` 私有 seam 构造 `asset_data`。
- 要求 `K != kind::undefined`、`asset_data_impl_type_t<K>` 是对象类型且可 move 构造。
- 创建来源只有 `create_kind`：`manual` 表示代码直接创建，`recipe` 表示由 recipe 节点创建。`asset_data` 不保存 revision、generation 或内容身份；recipe revision 属于 `detail::recipe_node` 的 graph-local 状态。

为什么按 kind 做类型擦除，而不是继承/虚函数：

- 引擎不需要在 asset_data 上做运行时分派；消费者按 kind 拿具体类型即可。
- 避免 vtable 和 RTTI，满足 `-fno-rtti` 构建；让 `asset_data` 保持平凡布局和稳定 ABI。
- kind 标签同时是“这个值能不能 cast 成 T”的唯一判据，规则简单、可审计。

## 4. 发布代际（generation）

- `generation_type` 是 manager 发布表的 epoch；`initial_generation == 0`。
- generation **不存储在 asset_data 上**：值对象的身份由指针表达；generation 描述“整张已发布表观察到第几版”。
- 每个**非空** commit 批次在 state unique lock 内推进一次 generation；空 plan/空值不推进。
- readers 在 shared lock 内同时读取值/generation，因此 `get(range, out_generation)` 和 `compute_updates` 返回的值与 generation 属于同一表版本。
- `asset_generation()` 是 atomic acquire load，可以无锁读；它只保证单调不减，不保证与随后 `get()` 的值属于同一版本（要强一致需用 range `get` 的 out 参数）。

设计理由：把版本放在“表”而不是“值”上，避免每个 asset_data 携带 epoch 字段，也避免“旧值指针 + 新 generation”这种不一致组合；增量更新只需比较指针身份。

## 5. slot 与发布表

`detail::asset_slot`：

- 与 URI 一一对应；`asset_slot_set` 用 `make_shared` 创建，地址稳定。
- `data_` 私有，只有 `asset_slot_set` 可在 manager state 锁内读写；lease 只持有 `shared_ptr<asset_slot>`，从不暴露 slot 指针。
- `use_count()` 是原子需求计数；`add_use()`/`remove_use()` 私有，仅 `asset_lease` 调用。
- `data_ == nullptr` 表示“已登记需求但尚未加载”。

`detail::asset_slot_set`：

| 方法 | 锁要求 | 语义 |
| --- | --- | --- |
| `find`/`contains`/`size`/`use_count`/`data_of` | shared 或 unique | 读 slot 表/数据/需求计数 |
| `find_or_create` | unique | 查找或创建 slot；先分配后插入，失败不留 null entry |
| `publish(uri, data)` | unique | 替换单 slot 数据；缺失时创建；null 表示卸载 |
| `advance_generation()` | unique | 表级 epoch +1，每个非空 commit 批次一次 |
| `generation()` | 无锁 | atomic acquire load |

发布路径（当前由 coordinator commit 调用）：

```
commit_plan:
  state_.slots.publish(uri, data)  // 每个产出值
  state_.slots.advance_generation() // 非空批次一次
```

slot 的生命周期独立于 manager：`asset_slot_set` 与所有 lease 通过 `shared_ptr` 共享 slot；因此 lease 可以在 manager 销毁后继续安全析构。slot 本身不自动回收（reaping 未实现）。

## 6. `asset_lease`：需求集合

`asset_lease` 是“我要这些 URI 保持加载”的 RAII 声明：

- 每个唯一 URI 恰有一条需求引用；构造/复制/merge 增加 `use_count`，erase/析构减少。
- 公开接口：`is_attached()`、`size()`、`contains(uri)`、`erase(uri)`、`erase(span)`、`merge(const asset_lease&)`、`merge(asset_lease&&)`。
- 拷贝：为每个 URI 增加一条需求；分配失败时回滚已增加的计数。
- copy merge：幂等并集；目标已有 URI 保留目标条目，源保持不变。
- move merge：消费源；缺失 URI 转移引用，重复 URI 释放源的引用并移除，所以成功 move 后源为空。
- erase/析构只做原子减；不释放 data、不移除 slot。
- 无内部同步；map 操作需单线程或外部串行化，计数是原子的。

为什么 lease 是多 URI 集合而不是单 URI：

- 一次 acquire 通常对应一组资源（材质 + 纹理 + mesh）；批量 lease 减少调用点和 map 分配。
- `asset_set` 可以把多次 acquire 的 lease 合并成一个需求集合。
- merge 支持增量需求，而不必重建整个集合。

## 7. `asset_set` 与 snapshot

`asset_set` 是调用方侧的“跟踪集合”：

- 私有持有 manager 指针、一个 `asset_lease`、一个 `uri → shared_ptr<asset_data>` map、最近 update 的 generation；move-only、无内部同步。
- `acquire`：调用 manager acquire，merge lease，`try_emplace` 每个 URI 为 null（已有条目不重置），返回 manager 的 load handle。
- `update`：把 `data_` 直接交给 `manager::compute_updates`，原地 `insert_or_assign` 变更项（null 清值但保留键），记录 generation，返回计数。
- `get(uri)`：读跟踪 map；不触发加载。
- `pin()`：把整张 map 复制到新的 `shared_ptr<const data_map>`，返回不可变 snapshot。

`asset_set::snapshot`：

- 不可变、可复制/移动、并发只读安全；持有自己的 map 和值，因此可以比 asset_set/manager 活得久。
- 公开 `generation()`、`get(uri)`、`contains(uri)`、`size()`、`data_map` 别名。
- 键集合是 pin 时刻 asset_set 的完整需求集合；null 值表示“已需求但未加载”。

设计取舍：

- `asset_set` 本身不是一致性边界：`get()` 读当前 map，可能在 update 中途看到部分状态（update 仅提供 basic guarantee）。
- `snapshot` 才是帧级一致视图；每次 pin 复制 map（O(n)），调用方应按帧/使用边界 pin，而不是每 URI pin。
- 不在 `asset_set::update` 中隐式触发加载；加载由 acquire 负责。

## 8. 并发与生命周期设计

| 对象 | 同步设计 | 生命周期 |
| --- | --- | --- |
| `asset_data` | 构造后不可变；const 访问无锁安全 | `shared_ptr` 共享；最后一个持有者释放 |
| `asset_slot::data_` | manager state 锁保护 | slot 由 slot_set + lease 共享 |
| `asset_slot::use_count` | 原子 | lease 析构可发生在 manager 之后 |
| `asset_slot_set::generation` | 原子 | 属于 manager；读无锁 |
| `asset_lease` | 无内部同步；计数原子 | 可与 manager 生命周期解耦 |
| `asset_set` | 无内部同步 | manager 必须比 set 活得久 |
| `snapshot` | 不可变 | 可独立于 set/manager 存活 |

硬约束：

1. manager 必须比 `asset_set` 和所有 acquire 调用活得久。
2. lease 通过 `shared_ptr` 可在 manager 销毁后继续存活并安全析构。
3. `get()`/`pin()` 返回的 `shared_ptr` 让旧版本在调用方持有期间继续存活。
4. 每个 `make_asset_data` 产出的对象身份唯一；旧值由最后一个 `shared_ptr` 持有者释放。
5. lease 存活 ⇒ `use_count >= 1`；`use_count == 0` 只是回收的必要条件（当前不回收）。

## 9. 不变量

1. `asset_data::kind()` 非 `undefined`，且与 `impl_` 的实际类型对应；`cast<K>` 依赖该一致性。
2. 同一已发布值 ⇒ 同一指针；重新发布 ⇒ 新指针。
3. 单个 `asset_lease` 内每个 URI 至多一条需求引用；`manager::acquire(span)` 的 lease 大小等于唯一 URI 数。
4. `asset_set` 的 map 键集只增不减；`loaded_count + missing_count == acquired_count`。
5. snapshot 的键集 == pin 时 asset_set 的 map 键集；generation 是最近一次 update 记录的 generation。
6. 发布批次非空时 generation 恰好 +1；generation 单调不减。
7. slot 的 `data_` 只在 manager state unique lock 内替换；shared lock 下读到的是某个完整版本。
8. `asset_data` 不保存 revision，也不承担 graph-local recipe revision 语义；两者只通过“recipe 节点创建了该值”这一来源关系关联。`compute_updates`/`asset_set::update` 只用 `shared_ptr` 身份和 asset generation 判定变化，不读取 node/graph revision。

## 10. 明确不在本模块

- recipe 描述/图/定义：见 [recipe-design.md](recipe-design.md)。
- 加载计划/执行/提交：见 [load-design.md](load-design.md)。
- manager 门面与锁编排：见 [manager-design.md](manager-design.md)。
- 回收、cache、any_value/instance：见 [asset-todo.md](asset-todo.md) 与 [load-todo.md](load-todo.md)。
