# Manager 门面设计

> 状态：截至 2026-12-30，manager 只拥有一个 owner-only `slot_table`；
> legacy asset-data 表已删除。公开 `acquire`、generic `get(uri)`、range `get`、
> `compute_updates`、`asset_count`、`asset_contains`、`asset_generation` 已退役。
> anchor 统计通过返回 `anchor_statistics` 值快照的 `stats()` 提供；加载只通过
> `spawn_load()` 返回的 `load_handle_type` 提供。

## 1. 角色

manager 是资源身份、共享版本、anchor 生命周期和 recipe 加载的公开门面。它：

- 保存 committed recipe graph；
- 拥有 slot table、producer registry 和 load coordinator；
- 受理 bindless anchor 与托管 URI anchor，包括尚未提交的 future URI；
- 将 recipe update 转为定义并提交给 coordinator；
- 提供 typed 当前值查询、快照、anchor 统计、加载请求观察和 owner 诊断。

它不负责线程池实现、GPU/渲染资源或帧准备策略。

## 2. 成员布局

```text
manager
  ├─ producers_        producer registry（先声明，先构造/后析构）
  ├─ slot_table_       owner-only slot/version table
  ├─ state_            recipe_graph + state shared_mutex
  └─ coordinator_      unique_ptr，引用 state 与 slot_table
```

`state_` 的 mutex 只保护 graph；slot-table 有自己的 mutex。协调器的锁嵌套顺序
固定为 coordinator → state → slot。`manager.hpp` 为按值持有 graph/registry/
slot-table 的成员而包含对应 detail 头文件；这是公开头文件中允许的 detail
包含例外。

## 3. 公开接口契约

### 3.1 构造/析构

- 构造可早于 `default_scheduler().init()`；实际加载提交时报告 scheduler 错误。
- manager 不可复制/移动；析构会 join coordinator 的所有 in-flight job。

### 3.2 bindless 生命周期

- `make_anchor()`：创建 unbound bindless slot，返回一个 owner。
- `adopt(handle)`：以具体 owner 创建 ready bindless slot。
- `publish(anchor, handle)`：替换 bindless 当前版本；URI slot/foreign anchor 拒绝。
- `query(anchor)`：读取当前资源可用性（ready/unbound）；空/foreign 返回 invalid。
- `pin(anchors)`：返回独立 snapshot，并作为 pending-release 的安全维护点。
- `reap_pending()`：显式回收零 owner 的排队 slot。

### 3.3 URI anchor 生命周期与加载

- `make_anchor(uri)` 接受任意合法 URI，而不仅是当前已提交的 terminal recipe；
  无效 URI 抛 `std::invalid_argument`，两个重载都返回 `anchor_handle`；
- 取得稳定 URI slot、增加 owner，不创建 legacy 记录；
- `make_anchor` 不提交任何 load；绑定本身只是 demand/identity 操作；
- 当前未知、intermediate 或 terminal 都只创建/保留稳定 anchor；后续 terminal
  commit 发布到同一 slot，已有 anchor 自动观察到版本；
- URI slot 可以在没有 committed recipe 时仅作为 live anchor 的稳定身份存在，
  不持有当前版本，也不会被加载。

### 3.4 读取、统计与加载

- `get<T>(uri)`：从 slot-table 当前 owner 构造 `shared_handle<const T>`；不创建
  slot、不加 demand；缺失/未加载/类型不匹配返回空；
- `use_count(uri)`：slot 当前 owner 数；
- `recipe_revision()`：graph-local revision；
- `stats(anchors)`：返回调用时刻的 `anchor_statistics`（total/ready/missing），
  不触发或观察加载；容器通过 `stats()` 委托同一入口；
- `spawn_load(uri)` / `spawn_load(span<const uri>)`：显式提交一个 load-only
  request，返回 `load_handle_type`；不创建 anchor/demand，也不在任何 slot 保存
  请求或结果。空批次成功，无效 URI 返回 `invalid_argument`，未知或
  intermediate 目标由请求 handle 报告错误。

没有 generic `get(uri)`、range `get`、`compute_updates`、`asset_count`、
`asset_contains`、`asset_generation` 或公开 `acquire`。

### 3.5 recipe 提交

- `spawn_upsert_recipe` 把 `desc::recipe` 转为定义；URI/kind、依赖、producer
  查找、参数绑定和 producer validate 都在提交前完成；
- 插入式图校验、环检测和执行由 coordinator 负责；
- 返回 typed load handle，错误/取消在 expected 值中报告。

## 4. 锁与线程安全

- `query`/`pin`/`stats`/`get<T>`/`use_count` 读取 slot-table，使用其短路锁；
- recipe 校验与 graph 读取使用 state shared lock；
- commit 使用 state unique lock 后再发布到 slot-table；
- 禁止先拿 slot-table 再拿 state；
- anchor 析构只入 pending 队列，不在管理锁内析构内容；
- 公开查询和 anchor 请求可并发，返回值持有 owner/slot 以保持内存安全。

## 5. 生命周期

- manager 必须比所有门面调用和 anchor 请求活得久；
- snapshot、shared_handle、shared_owner 可在 manager 析构后继续读取固定版本；
- anchor_handle 保持 slot 记录，但不保持 manager 门面；
- coordinator 析构 join 所有任务；scheduler `close()` 持有 live scope 并排空
  子 scope。manager 与 `close()` 可以并发析构，两个 join 由共享 scope 串行化。

## 6. 不变量

1. manager 只有一个 slot table，不再维护 legacy asset table；
2. anchor 是 demand 权威；loading handle/snapshot 不是 demand；
3. terminal 输出才进 URI slot，intermediate 只留在 plan；
4. 旧版本不修改，旧句柄继续保活；
5. typed 读取不触发加载，也不登记需求；
6. load handle 只观察加载，不携带资源版本；
7. graph revision 与 slot-table generation 分离。

## 7. 明确不在本模块

- recipe 查询/编辑 API；
- reload/intermediate cache；
- prepared frame state；
- GPU 派生、渲染资源生命周期。
