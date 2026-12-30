# Manager 门面实现现状

> 状态：截至 2026-12-30，manager 已接入 producer registry、owner-only
> slot_table、私有 graph state 和 load coordinator。公开 `acquire` 及 legacy
> asset-data 查询已删除；绑定由 `make_anchor` 提供，显式加载由
> `spawn_load(uri/span)` 提供，资源统计由返回 `anchor_statistics` 的 `stats()`
> 提供，加载请求观察由 `spawn_load` 返回的 `load_handle_type` 提供。recipe
> 查询/编辑 API 尚未实现。

## 1. 文件与成员

- `manager.hpp/.cpp`：门面、bindless API、anchor 请求、typed 读取、anchor 统计；
- `detail/slot_table.*`：slot、shared owner、owner/reap；
- `detail/recipe_graph.*`：committed graph；
- `detail/producer_registry.*`：producer id/参数绑定；
- `detail/load_coordinator.*`：请求、准入、执行、提交。

manager 成员顺序为 producer registry、slot_table、state、coordinator；该顺序
保证 graph definitions 的 producer 指针和 coordinator 引用不悬空。

## 2. 构造/析构

- 构造时创建 slot_table 与 coordinator；coordinator 只引用 state 和 slot_table；
- 析构由 coordinator 取消/join 所有任务，然后销毁 graph 和 registry；
- manager 析构可以与 `scheduler::close()` 并发；共享 scope 串行化两条排空路径，
  scheduler 在关闭期间持有 live scope 的强引用；
- slot_table 是 shared_ptr，`stats()` 在调用期间通过它读取当前版本。

## 3. bindless 与 URI anchor

- `make_anchor`/`adopt`/`publish`/`query`/`pin`/`reap_pending` 已在
  slot_table 实现；
- `make_anchor()` 创建 bindless anchor；`make_anchor(uri)` 只校验 URI 合法性并调用
  `slot_table::make_anchor(uri)`；无效 URI 抛 `std::invalid_argument`，两个重载都
  返回 `anchor_handle`；不读取 graph、不提交 load；slot 已存在时复用稳定身份；
- 未知、intermediate 或 terminal URI 都保持纯绑定语义；后续 terminal commit
  直接发布到同一 slot；
- `spawn_load(uri)`/`spawn_load(span)` 校验并去重目标，构造 load-only request
  交给 coordinator，返回 `load_handle_type`；不创建 anchor/slot，也不向 slot
  记录请求或结果；
- 空批次返回已完成的成功 handle；无效 URI 返回 `invalid_argument`；未知或
  intermediate 目标由 coordinator 的请求 handle 报告错误；
- terminal→intermediate 变更在 coordinator commit 中检查 live owner；无 owner
  时 retire URI slot；升级回 terminal 后由 update publish 新版本。

## 4. typed 读取与 use_count

- `get<T>(uri)` 调用 `slot_table::published_owner`，返回
  `shared_handle<const T>`；它不创建 slot、不加 owner、不改变当前版本；
- 类型不匹配时 `shared_handle` 为空；
- `use_count(uri)` 调用 `uri_owner_count`；只观察，不改变 demand；
- `recipe_revision()` 在 state shared lock 下读取 graph revision。

## 5. anchor 统计、load handle 与集合

- manager 的 `stats(anchors)` 调用 `slot_table::statistics`，返回调用时刻的
  `anchor_statistics`（total/ready/missing）；
- bindless anchor 也参与统计；空/foreign anchor 忽略，重复 anchor 按稳定 slot
  去重；统计不读取任何加载状态，也不增加 owner；再次调用可观察新的发布/释放；
- anchor_set/prefetch_set 提供 `stats()` 委托；prefetch_set 的内部 anchors 不作为
  公开句柄暴露；manager 和容器都不再提供 anchor-aware `load()`；
- 加载只通过 `spawn_load(uri/span)` 显式提交，由调用方选择 URI；
- `spawn_load(uri/span)` 不在 slot 保存 observer；加载进度、完成、取消和失败只
  通过 `load_handle_type` 观察。

## 6. recipe 定义与提交

- `make_recipe_definition` 完成 URI/kind、依赖规范化、producer 查找、source
  参数绑定和 `validate`；
- 参数错误通过 handle 的 expected 值提前完成；producer 抛异常按现有约定转换；
- `spawn_upsert_recipe` 负责 batch 去重/prebuild，然后提交 update request；
- coordinator 负责 graph 校验、环、执行、取消、进度和成功门控提交。

## 7. 测试覆盖

- `resource_model_test.cpp`：构造/成员、bindless/anchor、role 变更、prefetch、
  load handle 成功/失败、anchor 统计、coordinator deferral/取消/并发、typed 读取、
  revision、load plan/executor 契约；
- `resource_flow_test.cpp`：真实 JSON recipe、typed 读取、anchor/prefetch
  统计与请求完成、snapshot、非发布中间值；
- `anchor_test.cpp`：slot/snapshot/bindless/anchor_set；
- `shared_owner_test.cpp`：owner/handle/view token 规则。

## 8. 已知限制

- recipe 查询/编辑 API 未实现；
- reload 入口未实现；
- manager 不提供 `asset_generation` 等 legacy 聚合观察入口，需要 generation 的
  调用方从 snapshot/table 观察；
- commit merge+publish 的完整事务/回滚仍为 TODO；
- 上层 prepared frame state 仍未实现。
