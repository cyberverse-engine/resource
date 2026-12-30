# 资产模型实现现状

> 状态：截至 2026-12-29，资产模型已迁移到 `shared_owner` + `slot_table`；
> `asset_data`/legacy slot 双表已删除。bindless 与 URI-bound 资源都走统一
> owner 计数和 pending-release/reap 路径。prepared frame state 和
> intermediate cache 仍不在本模块。

## 1. 文件与实现位置

- 共享引用：`shared_owner.hpp`、`shared_handle.hpp`、`view.hpp`；
- 槽位与版本表：`detail/slot.hpp`、`detail/slot_table.hpp/.cpp`；
- anchor 与 snapshot：`anchor_handle.hpp/.cpp`、`snapshot.hpp`、
  `detail/snapshot_data.hpp`；
- 消费容器与 anchor 统计：`anchor_set.hpp/.cpp`、`prefetch_set.hpp/.cpp`、
  `anchor_statistics.hpp`；
- manager：`manager.hpp/.cpp`；
- 统一测试：`test/anchor_test.cpp`、`test/resource_model_test.cpp`、
  `test/resource_flow_test.cpp`。

`asset_data.hpp/.cpp`、`detail/asset_slot.hpp` 和
`detail/asset_slot_set.hpp/.cpp` 已删除，不再出现在 CMake 列表或 umbrella。

## 2. shared_owner 与 typed handle

- `shared_owner` 保存类型擦除的 shared owner、type token 和可选 mutable
  pointer；构造后不可变。
- `make_shared_owner` 从 `shared_ptr<T>` 或 `shared_ptr<const T>` 构造；空
  owner 返回空。
- `shared_handle<T>` 做 token 检查；`T` 为 const 时只做 const 访问；mutable
  handle 需要 owner 创建时带 mutable 权限。
- `view<T>` 只借用，不延长生命周期。
- 该层不依赖 RTTI；`test/rtti_free_compile.cpp` 是编译期检查。

## 3. slot 与 slot_table

`detail::slot` 保存：

- 稳定 id、binding（`uri`/`bindless`）、可选 URI；
- 原子 owner count；
- 当前 `shared_owner`；
- pending-release 标记和释放队列链接。

`detail::slot_table` 提供：

- bindless anchor 创建、adopt/publish/query；
- URI anchor 请求、URI slot 保证存在、owner 计数、terminal 降级 retire；
- `published_owner(uri)` 只读查询，不创建 slot、不加 owner；
- `statistics(slots)` 按当前版本统计固定范围 anchor；
- `query(anchor)` 只读报告 ready/unbound/invalid；
- 最后 owner 释放入队，`reap_pending` 安全释放并推进 generation。

URI slot 在零 owner 回收后保留身份并清除当前版本；bindless slot 则被移除。所有
版本析构在 table 锁外发生。

## 4. 发布、统计与加载

- update/load-only commit 只在 terminal URI 上调用 `slot_table::publish(uri, owner)`；当前 owner
  被替换，旧 owner 由 snapshot/handle 继续持有。
- manager 的 `stats()` 从固定范围的 slot 当前版本统计 total/ready/missing 并返回
  `anchor_statistics`，不读取任何加载状态。
- bindless anchor 参与统计；空/foreign anchor 忽略，重复 anchor 按 slot 去重。
- 加载请求及其进度、完成、取消和失败只属于 `load_handle_type`，不写回 slot。

## 5. 消费路径

- `anchor_set::pin()` 通过 `manager::pin()` 取固定版本切面并顺带执行安全的
  pending release 回收；`stats()` 返回批量资源统计快照。
- `prefetch_set` 内部持有 URI anchors；`stats()` 统计全部内部成员，erase/destroy
  释放 demand；加载由调用方通过 `manager::spawn_load()` 显式提交。
- render-core 的 scene mesh cache 已使用 anchor_set + 独立 snapshot；资源绑定
  层使用 `shared_owner` 而不是 `asset_data`。
- `manager::get<T>(uri)` 是点查询，不替代 snapshot 的帧内版本一致性。

## 6. 测试覆盖

`anchor_test.cpp` 覆盖 bindless slot、snapshot、owner 复制、pending release、
anchor_set 和 anchor 统计。`resource_model_test.cpp` 覆盖 anchor 生命周期、
role 变更、prefetch use_count、load handle 成功与失败。`resource_flow_test.cpp`
覆盖 typed read、anchor/prefetch 统计与请求句柄、scheduler 异步加载和 snapshot
一致性。
`shared_owner_test.cpp` 覆盖 token/const/mutable 规则。

## 7. 已知限制

- prepared frame state 的帧边界发布尚未实现；
- intermediate 缓存/多失败域尚未实现；
- commit merge/publish 仍只有 basic guarantee，事务回滚为 TODO；
- 非渲染消费路径的 shared_handle/GPU lease 统一策略仍由各模块自行承担。
