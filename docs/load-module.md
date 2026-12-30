# 加载与执行实现现状

> 状态：截至 2026-12-29，update/load-only 的队列、计划派生、claims 准入、
> deferral、波前执行、成功门控提交、terminal 发布、取消和进度均已接入 manager。
> load plan/result/executor 为 owner-only，`asset_data` bridge 已删除。reload、
> 多失败域、intermediate cache、事务回滚尚未实现。

## 1. 文件与职责

- `load_request.hpp`：轻量意图（update/load-only/reload、sequence）；
- `load_claims.hpp/.cpp`：reads/writes 与冲突判断；
- `load_plan.hpp/.cpp`：不可变计划与不变量校验；
- `load_plan_build.hpp/.cpp`：从 graph/request 派生 plan；
- `load_executor.hpp/.cpp`：依赖深度分波执行；
- `load_job.hpp`：job 生命周期、owner-only result 与 completion；
- `load_coordinator.hpp/.cpp`：准入、执行调度、取消、提交；
- `producer_registry.hpp/.cpp`：producer 查找与参数绑定。

## 2. 请求、claims、plan

- `load_request_kind::acquire` 是负载侧的 load-only 内部名称，不对应已退役的
  公开 `manager::acquire`。
- 当前的公开加载入口只有 `manager::spawn_load(uri)`/`spawn_load(span<uri>)`；
  `make_anchor` 只建立绑定，资源和容器只提供 `stats()` 统计快照。
- update request 携带 definitions；load-only 携带 targets；`submission_sequence`
  由 coordinator 分配。
- claims writes 保守覆盖整个 plan 子图，冲突请求延后；多个不冲突 job 可并行。
- `load_plan::input_map` 与 `load_result::values` 使用
  `std::unordered_map<uri, std::shared_ptr<const shared_owner>>`。
- plan 校验节点定义、URI/kind、非空 producer、依赖邻接和依赖优先顺序。

## 3. 计划派生

- published lookup 读取 `slot_table::published_owner`，不创建 slot、不加 owner；
- update 在候选 map 上覆盖 definitions，检查缺失依赖和环，传播 dependents；
- load-only 跳过已有当前 owner 的目标；没有当前 owner 时闭合其依赖；
- materialized input 保守要求整个依赖子树都已物化，否则重新加载。

## 4. coordinator

- `spawn_load` 创建 handle/completion state，入队并 pump；
- `pump` 在 state shared lock 下派生 plan；若依赖/目标可能由 active/pending
  update 提供则延后；
- 准入时将 request/plan/claims/completion 放入 active registry，并在 coordinator
  mutex 内提交到 task scope；
- 执行成功后 `on_job_finished` 在 state unique lock 下提交：
  - update：校验角色变更、merge 子图、推进 revision；
  - load-only：只发布目标 terminal；
- 失败/取消不提交且不修改任何 slot；错误只写入该次请求的 handle 完成状态，
  slot 不记录加载失败或请求 observer；
- job 提交/报错/取消都写入 handle 的 expected 值；completion state 同时承载
  runtime progress；
- 析构请求 stop、关闭 scope、join，并将未准入请求以取消完成。

## 5. executor

- `build_execution_layout` 计算深度波并校验 materialized 输入；
- 每波通过 `async_when_all` 并发执行；结果槽按 load_order 索引；
- 输入 owner 直接放进 `producer_input.value`，kind 取依赖 URI；
- producer 返回 owner 后直接写入结果槽，不再包装 asset_data；
- 第一处失败停止本波并丢弃结果；取消/后续失败不提交；
- progress 在每波完成后以完成节点比例回调。

## 6. producer registry

- immutable id→`unique_ptr<producer_base>`，无运行时注册/替换 API；
- `bind_params` 解析 source 参数并返回 decoded 结果；
- producer 返回的 error_code 透传，抛异常转换为 `invalid_argument`；
- producer 生命周期由 manager 的 registry 按声明顺序先于 graph 析构。

## 7. 测试覆盖

`load_executor_test.cpp` 覆盖链/菱形/独立兄弟布局、materialized input、真实并发、
首错 sibling、跳过后续波、取消、null producer、计划派生与目标去重。

`resource_model_test.cpp` 覆盖 manager 调度、deferral、取消、独立请求并发、
失败不提交、graph revision、成功 update 发布以及 load-only 的内部提交路径。
`resource_flow_test.cpp` 覆盖真实 JSON 配置、producer 参数与端到端发布。

## 8. 已知限制

- 单 plan 单失败域；无多 closure/部分成功；
- reload 未实现；
- 无 intermediate cache，loaded plan 的中间结果只在一次 plan 生命周期内存在；
- merge+publish 仍非完整事务，publish 失败可能留下部分 slot 变化；
- 未实现 recipe 查询/编辑；
- 非冲突请求的细粒度读写 claims 仍以整图 writes 保守处理。
