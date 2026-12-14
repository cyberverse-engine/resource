# 资产模型实现现状

> 模块：资产模型（`asset_data`、`version`、`asset_slot`/`asset_slot_set`、`asset_lease`、`asset_set`/`snapshot`）
>
> 设计见 [asset-design.md](asset-design.md)；剩余工作见 [asset-todo.md](asset-todo.md)。
>
> 状态：除“零需求回收（reaping）”外，本模块已实现。发布路径（`publish`/`advance_generation`）已由 coordinator commit 使用；`asset_set` 的 acquire/update/get/pin 均已接入 manager。

## 1. 文件与实现位置

| 文件 | 内容 |
| --- | --- |
| `src/cyberverse/resource/version.hpp` | `generation_type`、`initial_generation` |
| `src/cyberverse/resource/asset_data.hpp` | `asset_data_impl_type`、`create_kind`、`asset_data`、`make_asset_data`、`detail::asset_data_access`、`cast` |
| `src/cyberverse/resource/asset_lease.hpp/.cpp` | 多 URI 需求集合、copy/move/merge/erase |
| `src/cyberverse/resource/asset_set.hpp/.cpp` | 跟踪 map、update、snapshot、pin |
| `src/cyberverse/resource/detail/asset_slot.hpp` | 内部 slot（无 .cpp；构造/访问内联） |
| `src/cyberverse/resource/detail/asset_slot_set.hpp/.cpp` | slot map、`find_or_create`、`publish`、`advance_generation` |

`asset_data` 的工厂与 access seam 都在头文件内联；`asset_data` 本身没有 .cpp。`asset_slot_set` 的 `find`/`contains`/`size`/`use_count`/`data_of`/`generation` 内联，`find_or_create`/`publish`/`advance_generation` 在 `.cpp`。

## 2. `asset_data` 实现

- `asset_data` 是 `final` 类，删除复制/移动构造与赋值，析构 `= default`；无虚函数。
- 私有字段：`kind_`、`create_by_`、`impl_`（`std::shared_ptr<void>`）。
- 私有构造函数断言：
  - `kind != kind::undefined`；
  - `impl_ != nullptr`。
- `cast<K>()`（const/非 const）：`kind() == K ? static_cast<...*>(impl_.get()) : nullptr`；不匹配返回 null；不使用 RTTI。
- `make_asset_data<K>`：
  - `static_assert` 要求 `K != undefined`、impl 是 object、可 move 构造；
  - `std::make_shared<asset_data_impl_type_t<K>>(std::move(impl))` 保留 concrete deleter；
  - 转成 `shared_ptr<void>` 后经 `detail::asset_data_access::make` 构造 `asset_data`；
  - 返回 `shared_ptr<asset_data>`，永不为 null（分配失败抛 `std::bad_alloc`）。
- `asset_data_impl_type<K>` 主模板只有声明、没有 `type`；未特化的 kind 在 `make_asset_data`/`cast` 处编译失败。库内**没有**提供任何特化，由拥有数据类型的模块自行特化。
- `asset_data` 不保存 revision 或 generation；recipe revision 属于 `detail::recipe_node` 的 graph-local 状态。

RTTI-free 保障：`test/rtti_free_compile.cpp` 作为 OBJECT target `cyberverse_resource_rtti_free_probe` 以 `-fno-rtti` 编译，包含 umbrella、工厂、cast 与 manager 使用点。

## 3. lease 实现

- 私有 `std::unordered_map<uri, std::shared_ptr<detail::asset_slot>> slots_`。
- `add(uri, slot)`：slot 为 null 直接忽略；`try_emplace` 成功才 `add_use()`，所以已有 URI 不会多计需求。
- 拷贝构造：先 `reserve`，逐个 `add`；异常时 `release()` 回滚已增加的计数后再抛。
- 拷贝赋值：copy-and-swap，失败时 `*this` 不变。
- 移动构造：直接 move map，计数不变。
- 移动赋值：先 `release()` 当前引用，再 move。
- 析构/`release()`：对每个 slot `remove_use()`，清空 map；不释放 data、不移除 slot。
- `erase(uri)`：找到后 `remove_use()` 并 erase；找不到 no-op；`erase(span)` 逐个调用。
- copy merge：自赋值直接返回；否则对源每个条目 `add`（幂等并集，源不变）。
- move merge：自赋值直接返回；遍历源：
  - 目标已含该 URI：对源的 slot `remove_use()`，从源 erase（释放重复引用）；
  - 否则 `slots_.emplace(uri, std::move(source_slot))`，再从源 erase（移动后的 shared_ptr 不再减计数）。
- 异常保证：copy 构造失败会 `release()` 回滚已增加的计数；copy 赋值 copy-and-swap（失败时 `*this` 不变）；merge 只给 basic guarantee（已处理条目保留）；移动/erase/析构不分配、不抛。

## 4. slot / slot_set 实现

`asset_slot`：

- 构造 `explicit asset_slot(uri)`，断言 URI 有效；不可复制/移动。
- `use_count()`：`use_count_.load(acquire)`。
- `add_use()`：`fetch_add(1, relaxed)`；`remove_use()`：`fetch_sub(1, release)`。
- `data_` 私有；`asset_slot_set` 是 friend（可直接读写）；`asset_lease` 是 friend（可调用 add/remove）。

`asset_slot_set`：

- `slot_map = unordered_map<uri, shared_ptr<asset_slot>>`；`generation_` 初始 `initial_generation`。
- `find_or_create`：先查；未命中时先 `make_shared<asset_slot>`，再 `emplace`；失败不会留下 null entry。
- `publish(target, data)`：`find_or_create` 后 `slot->data_ = std::move(data)`；只有创建 slot 可能抛 `bad_alloc`，赋值本身 noexcept；null 表示卸载。
- `advance_generation`：`fetch_add(1, acq_rel)`；每个非空 commit 批次调用一次。
- `data_of(nullptr)` 返回 null；`data_of(slot)` 返回 slot 的 data。
- 无内部锁；除 `generation()` 外都要求调用方持 manager state 锁（读用 shared，`find_or_create`/`publish`/`advance_generation` 用 unique）。

## 5. `asset_set` / `snapshot` 实现

`asset_set`：

- 字段：`manager* source_`、`asset_lease leases_`、`unordered_map<uri, shared_ptr<asset_data>> data_`、`generation_type generation_`。
- 构造：记录 `source.asset_generation()`。
- `acquire(uri)`：`source_->acquire(target)` → move lease 出来 `leases_.merge(...)` → `data_.try_emplace(target, nullptr)` → 返回 load handle。
- `acquire(span)`：同上，对每个输入 URI `try_emplace`（重复 URI 自动折叠）。
- `update()`：
  - `manager::updates_diff diff = source_->compute_updates(data_)`（直接把 map 作为 range 传入，不复制）；
  - 对 `diff.updated` 每项 `data_.insert_or_assign(key, std::move(value))`；
  - `generation_ = diff.generation`；
  - 统计 `updated`（diff 非空）、`updated_count`、`acquired_count = data_.size()`、`loaded_count`（非 null）、`missing_count = acquired - loaded`。
- `get(uri)`：查 `data_`；未 acquire/未加载返回 null。
- `pin()`：`std::make_shared<snapshot::data_map>(data_)` 复制整张 map，`snapshot{data, generation_}`。

`snapshot`：

- 默认构造为空（`data_ == nullptr`，generation 0）；copy/move 默认；不可变。
- `data_` 类型是 `std::shared_ptr<const data_map>`；copy 一个 snapshot 只复制 shared_ptr + generation，不复制 map。
- `get(uri)`、`contains(uri)`、`size()`、`generation()`；空 snapshot 的 get 返回 null、contains false、size 0。
- `asset_set` 是 friend，私有构造函数接收 `shared_ptr<const data_map>` 和 generation。

## 6. 已落地的发布与需求路径

- **需求**：`manager::acquire` 通过 `asset_lease::add` 增加 slot 的 `use_count`；lease 析构/erase/merge 减少；`manager::asset_use_count` 读取当前计数。
- **发布**：`detail::load_coordinator::commit_plan` 在 state unique lock 内对每个产出值调用 `asset_slot_set::publish`，非空批次调用 `advance_generation`；update 与 acquire commit 共用该路径。
- **观察**：`manager::get`/range `get` 读 slot data；`compute_updates` 比较 `shared_ptr` 身份；`asset_set::update` 应用 diff；`pin` 产生一致视图。revision 不参与 asset 更新判定：`asset_set` 只记录 asset generation，recipe revision 通过 `manager::recipe_revision()` 单独观察。
- **未落地**：`publish(null)` 的卸载路径没有真实调用者（manager 不主动卸载）；零需求回收没有实现；`asset_set::update` 的 null 清值分支只有 `compute_updates` 单测覆盖。

## 7. 测试覆盖

`test/resource_model_test.cpp` 中与本模块相关的用例：

- `make_asset_data stores one typed immutable value`：工厂、kind/create_by、cast 命中/不命中、指针身份、类型约束（编译期断言）。
- `create_kind has stable canonical names`：`to_string(create_kind)`。
- `asset_lease tracks a set of demanded assets`：acquire 后的 use_count、copy/move、erase、析构、merge。
- `asset_lease merge handles duplicate URIs`：copy merge 幂等、move merge 释放重复项、源为空。
- `asset_set tracks acquired URIs, updates and pins copies`：acquire/update/get/pin、snapshot 独立性、计数。
- `asset_slot_set publishes values and advances generation`：publish 创建/替换、null 卸载、generation +1、`data_of`。
- `compute_updates ignores recipe revision when the asset pointer is unchanged`：revision 前进但 asset 指针不变时 diff 为空，只更新 generation。
- 编译期断言覆盖 `asset_data` final/非多态/不可复制、`asset_data_impl_type`、`cast`、`asset_lease` 不暴露 `get()`、`asset_set::snapshot` 可复制等。

RTTI-free probe 覆盖公共头在 `-fno-rtti` 下的实例化。

## 8. 已知限制

- 没有 reaping：lease 释放后 slot 和 data 长期驻留；`asset_use_count == 0` 不会触发释放。
- `asset_data` 没有 revision；recipe revision 只存在于 graph node，不能当 asset_data 的内容身份。
- `asset_set::pin()` 每次 O(n) 复制 map；大集合下需要按帧/使用边界 pin。
- `asset_set::update()` 在分配失败时可能部分更新，只提供 basic guarantee；generation 不推进。
- `compute_updates` 假设调用方 URI 唯一；重复项由结果 map 去重，结果取决于遍历顺序。
- `snapshot` 持有 map 的 `shared_ptr`，复制 snapshot 便宜；但 `pin()` 总是新建一份 map，没有写时复制。
- `asset_lease` 的 merge 只给 basic guarantee；copy 构造会回滚，copy 赋值失败时 `*this` 不变；move merge 成功后才保证源为空。
- 没有 per-asset 版本/变更集；diff 只看指针身份，epoch 是表级的。
