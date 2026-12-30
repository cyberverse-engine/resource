# 资产模型设计（已迁移）

> 2026-12-29：`asset_data`、`make_asset_data`、`create_kind` 以及
> `asset_slot`/`asset_slot_set` 已删除。当前资产模型由 `shared_owner`、
> owner-only `detail::slot_table`、anchor/snapshot 和 typed `get<T>` 组成。
> 本页只保留迁移后的边界说明；旧 `asset_data` 的字段、工厂和双表语义不再存在。

## 1. 目标与范围

资产系统负责：

1. 用 `shared_owner` 保存一个具体资源实例的共享所有权；
2. 用 `shared_handle<T>` 固定一个可类型访问的具体版本；
3. 用 `detail::slot` 记录逻辑资源身份、当前版本、owner 计数和释放状态；
4. 用 `detail::slot_table` 统一保存 URI-bound 与 bindless 槽位；
5. 用 anchor 建立 demand，用 snapshot 固定版本切面；
6. 用 `manager::stats()` 返回 `anchor_statistics` 资源快照，用
   `load_handle_type` 观察一次加载请求。

资源 kind 属于 URI/recipe；`shared_owner` 不携带 kind。类型访问由 type token
完成，不依赖 RTTI，也不做 kind→类型映射。

## 2. 当前类型关系

```text
shared_owner ── shared_handle<const T> ── view<const T>
      │                    │
      └─ slot.current_version
      └─ snapshot 固定版本
      └─ load_plan/load_result 中的 owner-only 中间值

anchor_handle ── 稳定 slot + 一个逻辑 owner
anchor_set / prefetch_set ── 批量 owning anchors
anchor_statistics ── 调用时刻的资源统计值（total/ready/missing）
load_handle_type ── 一次加载请求的完成状态
manager ── graph + slot_table + coordinator + producer registry
```

- `shared_owner` 构造后不可变；可持有 concretely shared 的 mutable 或 const
  实例，并提供 token 检查。
- `shared_handle<T>` 拥有 owner；`view<T>` 只借用。
- `slot` 当前版本是 `std::shared_ptr<const shared_owner>`；旧版本由 snapshot、
  shared_handle 或其它 owner 保活。
- `slot_table` 是唯一发布表：URI slot 和 bindless slot 共用 owner 计数、
  pending-release 与回收路径。

## 3. 发布与观察

- 只有 load coordinator commit 发布 terminal 版本；bindless 资源由
  `manager::publish` 发布。
- 提交将一个具体 `shared_owner` 写入 slot 当前版本并推进 table generation。
  snapshot 在 pin 时记录 generation，不根据该代际自动刷新。
- `get<T>(uri)` 只读取当前 owner，不登记需求、不创建 slot。
- `manager::stats()` 从 slot 当前版本统计 ready/missing；返回值不读取加载状态，
  不是内容版本，也不增加 owner。
- `load_handle_type` 报告一次加载请求的进度、完成、取消和失败；slot 不保存它，
  也不保存请求结果。
- `use_count(uri)` 是 slot 的 anchor owner 数；它是诊断观察，不是 demand 申请。

## 4. 版本和生命周期

- 最后一个 anchor owner 释放只把 slot 放入 pending-release。之后
  `manager::pin()` 或 `reap_pending()` 在安全点释放资源。
- URI slot 保留稳定身份；零 owner 回收时清除当前版本。bindless slot 在零 owner
  回收时从 registry 移除。
- snapshot、shared_handle 和 GPU lease 保持具体版本存活；它们不延长逻辑 slot
  的 demand。
- 加载失败只由请求的 handle 报告，不修改 slot 当前版本；旧版本仍能通过已创建的
  snapshot 或 handle 读取。
- manager 必须比其 slot-table 操作活得久；snapshot/handle 可独立于 manager
  存活。

## 5. 不变量

1. 资源身份在 URI/recipe；具体 C++ 类型在 owner token。
2. 一个 slot 只有一个当前 owner；替换不修改旧版本。
3. terminal 输出才发布；intermediate 只在 plan 内流转。
4. URI slot 的 identity 稳定；bindless slot 没有 URI。
5. owner 计数只由 anchor 修改；table map 引用不是 demand。
6. 发布表 generation 与 recipe graph revision 是不同概念。
7. 不得重新引入 `asset_data`、create 元数据或第二张 legacy 发布表。

## 6. 明确不在本模块

- 加载计划/执行器（见 load 文档）；
- recipe graph 的提交语义（见 manager/load 文档）；
- GPU 派生、帧准备、渲染资源生命周期（见 render-core）；
- 文件系统、网络或 producer 实现。
