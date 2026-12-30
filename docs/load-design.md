# 加载与执行设计

> 状态：截至 2026-12-29，load plan、result、executor 已全部改为 owner-only；
> producer 输入/输出均为 `shared_owner`。`asset_data` bridge 已删除。请求仍分
> update 与 load-only（内部 kind 名为 `acquire`）两类；reload、多失败域、
> intermediate cache 尚未实现。

## 1. 目标与范围

加载模块负责：

- 将 recipe update 或 terminal 目标转换为依赖闭合的 load plan；
- 按 claims 做并发准入，按依赖深度分波执行 producer；
- 将执行结果限定在 plan 内，成功后提交 graph 与 terminal 版本；
- 通过 typed load handle 报告进度、完成、错误和取消。

不负责：线程池实现、GPU 上传/派生、渲染资源生命周期、中间结果持久缓存。

## 2. producer 契约

- 输入：`producer_input{name, kind, std::shared_ptr<const shared_owner>}`；
  `kind` 来自依赖 URI，`value` 只携带具体 owner。
- 输出：`stdexec::task<std::shared_ptr<const shared_owner>>`。
- producer 不接收 URI、不返回 kind 或 manager 记录；输出 kind 由 recipe
  definition 提供。
- 空输出视为 `io_error`；类型契约不匹配由下游 typed access 表现为空，不在
  executor 中恢复 kind 元数据检查。
- `load_params` 只处理 source 参数；decoded/empty 由 registry 透传。

## 3. 请求与计划

### 3.1 `load_request`

- `update`：携带 definitions，提交后合并子图并发布 terminal；
- `acquire`（内部 load-only 名称）：携带 targets，只发布目标 terminal，不合并；
- `reload`：当前返回 `operation_not_supported`。
- manager 的公开入口 `spawn_load(uri)`/`spawn_load(span<uri>)` 构造 load-only
  request；anchor 绑定和 `anchor_set::replace` 不会提交加载。

### 3.2 `load_plan`

- 持有一份完整依赖闭合的 `recipe_graph` 快照；
- `dirty_nodes` 是本次需要重算的根/传播集合；
- `load_nodes` 是本次必须产生的节点；
- `materialized_inputs` 是
  `uri -> std::shared_ptr<const shared_owner>`，来自 slot-table 当前 owner；
- `load_order` 是依赖优先的 load nodes 顺序；
- 整张 plan 是单一 all-or-none failure domain。

### 3.3 计划派生

- update：覆盖本地候选 graph，检查依赖/环，向反向依赖传播 dirty，再闭合；
- load-only：只保留没有当前 owner 的目标；不沿反向依赖扩展；
- published lookup 由 coordinator 在 manager state shared lock 下读取 slot-table
  当前 owner；
- 依赖没有 owner 时加入 load；有 owner 且其整个依赖子树都已物化时才可作为
  materialized input。

## 4. claims 与准入

- `load_claims` 包含 reads/writes URI 集合；write 保守覆盖整张 plan 子图；
- 多个不冲突 job 可并发，冲突的保持 pending；
- update 依赖或 load-only 目标可能由 active/pending update 提供时，请求延后
  而不是立即失败；
- 取消在计划完成后、准入前可见；已准入的取消通过 stop token 传给执行器。

## 5. 执行

- `detail::load_executor` 按 `1 + max(dependency depth)` 分波；
- 每波使用 `runtime::execution::async_when_all`，严格等待本波所有 sibling；
- 结果槽按 `load_order()` 索引，值类型是
  `std::shared_ptr<const shared_owner>`；不再包 `asset_data`；
- 第一处失败停止本波、等待 sibling、跳过后续波，不提交部分结果；
- 取消返回 `operation_canceled`；进度以完成波次比例报告。

## 6. 提交

- 执行成功后，coordinator 在 manager state unique lock 下提交；
- update 先校验/合并 plan 子图并推进 graph revision；
- terminal 输出直接调用 slot table 的 `publish(target, owner)`；
  intermediate 输出只留在 plan 内；
- load-only 只发布目标，不修改 graph revision；
- update 失败/取消不改变 graph；merge 后若 publish 失败仍存在 basic guarantee
  的事务 TODO，需要后续设计回滚/预分配；
- 失败或取消不得产生半更新可见。

## 7. job 生命周期与取消

- `spawn_load` 创建 completion state、记录 sequence、入队并立即 pump；
- pending 队列只保存 request + completion state；准入后成为 `load_job`；
- job 保存 request、plan、claims、result、completion 与运行状态；
- handle 是 `runtime::execution::handle<std::expected<void, std::error_code>>`；
  错误和取消通过 expected 值报告；
- coordinator 析构请求 stop、关闭 scope 并 join；pending 请求以取消完成；
- task scope 延迟创建，兼容 manager 先于 scheduler 构造。

## 8. 锁顺序与所有权

固定顺序：coordinator mutex → manager state mutex → slot-table mutex。
任何路径不得反向获取。spawn 在 coordinator mutex 内提交任务，但 job body 在
释放锁后才在 pool 上运行。completion 回调重新进入 coordinator 前必须释放其
锁。slot-table 锁内不析构 shared_owner。

## 9. 不变量

1. plan 是 immutable snapshot；执行不读 live graph；
2. 所有输入/输出都是 owner，不恢复 asset_data；
3. dirty/load 节点的依赖必须由 plan 内节点或 materialized input 满足；
4. 只有成功执行才提交；只有 terminal 输出才发布；
5. update 成功提交推进 revision 一次；load-only 不推进；
6. 取消/失败不发布部分结果；
7. load handle 是观察句柄，不携带内容版本或 kind。

## 10. 明确不在本模块

- GPU 资源创建、上传和绑定；
- prepared frame state；
- 未来可能需要的 intermediate cache 或共享 closure 失败域；
- recipe 查询/编辑接口。
