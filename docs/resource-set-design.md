# 消费侧资源集合、snapshot 与 prefetch 设计

> 状态：2026-12-30 设计已对齐；独立 snapshot、`anchor_set`（批量成员替换/pin）和
> `prefetch_set`（内部 owning anchors + erase/destroy 取消）已实现，见 §14 的已勾选
> 项。render-core 的 V0 scene mesh cache 已迁移到 `anchor_set` + 独立 snapshot；
> 公开 `asset_set`/`asset_set::snapshot` 已退役；prepared frame state 的帧边界指针
> 切换和 snapshot 复用仍待实现。`asset_data` 与 legacy 双表已删除；两个容器都
> 提供 `stats()` 返回 `anchor_statistics` 值快照（不增加 owner，也不固定版本）。
> 加载只通过显式 `spawn_load()` 提交，进度、完成与失败只由 load handle 报告。
> `anchor`/slot 层的设计见
> [anchor-design.md](anchor-design.md)，实施清单
> 见 [next-todo.md](next-todo.md) §13.7 与 §14。

## 1. 背景与结论

当前 `asset_set` 同时承担三种职责：

1. 通过 `asset_lease` 为 URI 注册 manager demand，并调用 `manager::acquire()` 触发
   加载；
2. 保存 `uri → shared_ptr<asset_data>` 的当前值缓存，通过 `update()` 和
   `compute_updates()` 增量同步；
3. 通过 `pin()` 把当前 map 复制成 `asset_set::snapshot`。

anchor/slot 模型把这三件事拆开以后，`asset_set` 就不需要作为目标设计中的消费者
容器存在：

```text
强 demand 持有                资源身份/版本
anchor_handle                 manager 的 slot table
      │                              │
      └─ anchor_set ──pin()──>    snapshot（固定版本切面）
                                       │
                         render/runtime 的准备数据（重计算）
                                       │
                              一次原子指针切换

prefetch_set：托管 URI 容器；内部为每个 URI 持有 owning anchor/demand，
              不固定版本、不产生 snapshot；erase/destroy 即取消
```

结论：

- snapshot **不必须从 asset_set 派生**；它应当是 manager/slot table 提供的一等
  immutable 类型，由 anchor 集合在帧边界 pin 出来；
- 新增强 demand 容器暂称 `anchor_set`，持有 `anchor_handle`，不保存内容版本、不复制
  `asset_data`；
- prefetch 的排队/取消通过 `prefetch_set` 内部的 owning anchor demand 表达：
  加入 URI 建立 demand，erase/destroy 释放 demand；不需要单独的 prefetch 取消
  状态，也不复用 asset_set 的值缓存/snapshot；
- 重计算（GPU 上传、派生网格/draw data 等）不在 `anchor_set` 或 manager 锁内完成；
  准备好的不可变状态通过一次指针切换发布；
- `asset_set` 是迁移期兼容入口，最终从公开消费面移除；prefetch 使用独立的 URI
  容器，不复用 `asset_set` 的 asset_data 值缓存/嵌套 snapshot；其 demand 由内部
  anchors 表达。

## 2. snapshot 独立于 asset_set

snapshot 是某一时刻对一组 anchor 的版本切面，而不是某个集合容器的附属数据。

### 2.1 类型与构造

概念上：

```cpp
// 由 manager/slot table 提供；不依赖 asset_set
std::shared_ptr<const resource::snapshot>
manager::pin(std::span<const anchor_handle> anchors) const;

// snapshot 只读、可复制、可并发解析
template <typename T>
shared_handle<const T> snapshot::resolve(anchor_handle anchor) const noexcept;
```

- pin 在 manager/slot table 的同一同步范围内读取所需 slot 的 `current_version`，
  复制 `shared_owner` 引用，记录本次切面的 generation；
- snapshot 的键是 slot/anchor 身份，不是 URI；其中的值可以是固定版本，也可以是
  “当前没有内容/不可用”的占位；
- snapshot 不增加 slot 的 owner/demand 计数，不触发加载，不解析新的当前版本；
- snapshot 可以比 manager/table 活得更久，持有它就能保持固定版本存活；它不持有
  manager 的加载服务；
- snapshot 本身不需要包含 URI，也不应该被当成 `asset_set` 的内部实现细节。

`asset_set::snapshot` 可以保留在迁移期的 legacy 路径中，但新消费路径只使用独立的
snapshot。snapshot 的构造不依赖 asset_set 是否存在。

### 2.2 和 frame 数据的关系

snapshot 只解决“同一帧使用哪些版本”的版本一致性问题，不负责派生数据。

render/runtime 可以在 snapshot 之上构造自己的不可变准备结果：

```text
snapshot（版本引用）
   │
   ├─ 派生 mesh buffer、draw packet、材质绑定、GPU 上传结果 ...
   │        （在 manager 锁外、按资源层允许的线程/任务执行）
   └─ prepared frame state = { snapshot, 派生结果 ... }
                                        │
                            帧边界一次指针对换/发布
```

派生结果不应该写回 snapshot，也不应该要求 manager 参与其计算。snapshot 是输入，
不是编译缓存。不同层可以有不同的 prepared state，但不能修改已经发布的 snapshot。

## 3. `anchor_set`：强 demand 容器

新容器暂使用 **`anchor_set`** 这个名字（也可在实现前改名为 `resource_set`，
但不建议继续沿用 `asset_set`）：

```cpp
class anchor_set {
public:
  explicit anchor_set(manager& owner);

  // 帧边界一次性替换成员；实现必须先保留新 anchor，再释放旧成员
  void replace(std::span<const anchor_handle> anchors);

  // 委托 manager/table 生成版本切面；不复制派生数据
  std::shared_ptr<const snapshot> pin() const;

  // 成员只读访问（返回当前强持有一组 anchor）
  // const view/计数接口在实现时确定
};
```

关键语义：

- 成员是 owning `anchor_handle`；容器持有它们就产生硬性 demand，不另外创建一套
  lease/demand 类型；
- 容器不保存 `asset_data`、`shared_owner` 或 URI→数据缓存；版本统一由 manager 的
  slot table 保管；
- 成员变更只在帧边界批量提交。提交时先取得新 anchor 的 owner，再释放被移除的
  anchor，避免出现“新版本尚未生效、旧 anchor 已经释放”的空窗；
- 容器不实现 `update()` 式的逐项同步，也不订阅 manager 发布；`pin()` 是显式拉取，
  由 manager 的 generation 判断是否需要新的 snapshot；
- 一个 frame 内所有 view 使用同一个 snapshot；成员变化从下一个帧边界开始生效。

### 3.1 一次指针切换

`anchor_set` 不需要把每个 anchor 的共享指针逐个改写来更新缓存。推荐用一个不可变的
成员状态对象：

```text
anchor_set 当前发布状态
  ├─ std::vector<anchor_handle> anchors
  └─ std::shared_ptr<const snapshot> versions   （可选缓存，按需生成）
```

帧边界构造下一份完整状态并一次性替换。旧状态仍被正在运行的 reader 持有时，其
anchor 的所有权和版本引用保持有效；最后一个 reader 释放旧状态后，旧 anchor 才释放。
新状态取得 anchor 的顺序必须早于旧状态释放，以避免 demand 的瞬时下降。

是否把 snapshot 缓存在 `anchor_set` 中不是本质要求：容器可以只提供 `pin()` 并返回
snapshot 指针；runtime 的 prepared frame state 才决定本帧实际发布哪一个 snapshot。
无论缓存放哪一层，都只能整体替换不可变指针，不能就地修改一份已发布的 snapshot 或
逐项更新 `uri→data` map。

## 4. 与 manager 的同步与重计算边界

### 4.1 显式 pull，不做后台同步

- manager 的 slot table 是当前版本的唯一所有者；anchor_set 不保存一份“当前值”；
- 在每个帧边界，runtime/调用方对当前需要的 anchors 调用 `pin()`。如果 table
  generation 和 anchor 集合都没有变化，可以复用上一次的 snapshot 指针；否则从
  manager 原子取得新的版本切面；
- manager 在帧中提交的新版本不影响已经 pin 的 snapshot；下一帧才可能看到新版本；
- old snapshot 持有的版本由 snapshot、`shared_handle` 和 GPU lease 保持，slot 的
  当前版本被替换或回收不影响它们；
- 不需要 callback、轮询 `compute_updates` 或复制 URI→asset_data map；snapshot 的
  生成是 O(所需 anchor 数) 的引用复制，在 manager 同步范围内完成。

### 4.2 重计算必须剥离

manager/table 的锁内只做身份/版本快照的固定，不做 GPU 上传、网格派生、颜色/材质
编译、drawable 排序或任何可能耗时的资源转换。需要这些结果的一方（通常是
render-core/runtime）以 snapshot 为输入在锁外准备：

1. 准备阶段持有新 snapshot；在可用的线程/任务上计算派生数据，结果写成新的不可变
   对象；
2. 所有派生结果完成后，构造包含 snapshot 和派生结果的 `prepared frame state`；
3. 只在帧边界把这个 state 以一次指针切换发布给消费者；未准备好的帧继续使用旧
   state，不能把“部分新 snapshot + 部分旧派生数据”暴露给 view；
4. 旧 state 的 in-flight 使用结束后，旧 snapshot、anchor 和内容版本按引用计数释放。

该 prepared state 属于 render/runtime 层，不属于 resource 库。resource 库只提供
slot/anchor/snapshot 和持有它们的 anchor_set；它不包含 GPU 派生、任务调度或帧
发布策略。

## 5. Prefetch

### 5.1 `prefetch_set` 通过拥有 anchor 表达 demand

prefetch 通过向托管内容容器（暂名 `prefetch_set`）加入 URI 来表达。为了让预取
内容在加载完成后不会因为引用计数为 0 立即进入释放队列，容器内部为每个 URI 持有
一份 owning `anchor_handle`：

- 容器接受任意合法托管 URI，包括尚未提交或当前为 intermediate 的 URI；future
  URI 先持有 unbound anchor，只有后续 terminal commit 发布内容后才变为 ready；
- `insert(uri)` 取得该 URI 对应的 anchor（由 manager 创建/查找），并持有它，因此
  增加 slot 的 `owner_count`、建立真实 demand 并允许加载；资源加载完成后不会因为
  “只有 prefetch”而立即释放；
- `erase(uri)` 或整个容器析构会释放对应的内部 anchor。没有其他 owner 时 slot 进入
  `pending_release`，由正常的 drain/回收流程处理。取消 prefetch 就是释放这个 owner，
  不需要单独的可取消状态机、取消回调或 soft refcount；
- prefetch_set 内部的 anchor 不作为使用中的资源句柄暴露，prefetch_set 也不提供
  snapshot、`resolve` 或版本缓存；它不固定某个版本，也不把资源自动纳入帧的
  snapshot；
- 因此 prefetch 在语义上是“预取意图”，在生命周期上是真实的 demand owner：它让
  资源保持加载/驻留，但不保证某个具体版本，更不替代 scene/消费者持有的 owner；
- 移除 prefetch 只释放这一份 demand，不回滚已经发布的版本、不推进 scene revision；
- 非托管资源不进入这个容器，由开发者自己的类直接持有 anchor/demand 并实现自己的
  预取/取消。

prefetch_set 可以按逻辑侧需求随时增删成员，不要求等到帧边界；它影响的是 demand
和加载，不会改变当前帧已经 pin 的 snapshot。是否把 prefetch_set 放在 resource
库、manager 还是 runtime 由实现决定，但它的成员关系必须是 owning anchors，不能
用“没有 owner 的软计数”替代。

### 5.1.1 anchor 统计与显式加载

- `prefetch_set::insert(uri)` 只建立内部 owner，不触发加载；
- `prefetch_set::stats()` 返回当前内部成员的调用时刻资源统计；
- `anchor_set::stats()` 提供对应接口；bindless anchor 参与资源统计；
- `manager::stats(anchors)` 和容器 `stats()` 返回 total/ready/missing 的
  `anchor_statistics` 值快照；不读取加载进度、失败或等待状态，不增加 owner、
  不创建 slot、不固定内容版本；发布或释放后再次调用即可；
- 不再提供 anchor-aware `load()`；需要加载时由调用方选择 URI 并调用
  `manager::spawn_load(uri/span)`；
- 加载进度、完成、取消和失败只由 `load_handle_type` 报告。

### 5.2 与 anchor_set 的关系：复用内部机制，不公开继承、不合并

`anchor_set` 和 `prefetch_set` 在实现上都可以持有 owning anchors，并共享内部的
anchor 所有权/引用计数机制；但二者对外的语义不同：

| | `anchor_set` | `prefetch_set` |
| --- | --- | --- |
| 成员来源 | 显式 anchor handle，可包含 URI/bindless | 只通过托管 URI 查找/创建，允许尚未提交的 future URI |
| 用途 | 消费者活跃需求；可 pin snapshot 供帧使用 | 预取意图；不提供 snapshot/内容解析 |
| 取消/更新 | 帧边界批量替换成员 | URI erase 或容器 destroy |
| 是否进入 snapshot | 由显式 pin 决定 | 不自动进入，也没有 pin 接口 |

不建议让 `prefetch_set` 继承 `anchor_set`：

- `prefetch_set` 若公开继承，调用者可以把它当作 anchor_set 使用，获得添加 bindless
  anchor 和 pin snapshot 等本不属于 prefetch 契约的能力；
- `anchor_set` 也不能作为 prefetch_set 的子类，因为它需要支持 bindless anchor 和
  snapshot，而且成员变更语义是帧边界批量替换而非 URI 增删；
- 两个公开容器合并后，必须额外区分“活跃成员/预取成员”，并回答 pin 时是否包含
  预取成员；这会让快照语义和生命周期重新纠缠。

建议让 `prefetch_set` 通过组合持有内部 anchors（或与 anchor_set 共用一个内部
demand 容器实现），不要做公开继承。这样两者共享引用计数/释放机制，但不会让对方
的 API 泄漏到自己的契约中。

### 5.3 asset_set::acquire 与 prefetch

当前 `asset_set::acquire(uri)` 会同时：

- 通过 `asset_lease` 增加 manager demand；
- 把 URI 放入 asset_set 的 tracking map 并以 null 初始化；
- 对没有已发布数据的 URI 提交加载请求；
- 之后的 `pin()` 会把整张值 map 复制进 snapshot。

其 demand 语义与“prefetch 需要保留加载结果”并不冲突；问题在于它还混合了
`asset_data` 缓存和 snapshot 发布。目标设计中保留独立职责即可：

- `asset_set` 的强 demand 由 `anchor_set` 或 prefetch_set 内部 anchors 负责；
- `asset_set::snapshot` 由独立 snapshot 取代；
- prefetch 使用 `prefetch_set`，它持有内部 anchor demand，但不再保存 asset_data
  或导出 snapshot；
- 迁移期 `asset_set` 可以继续服务旧 URI 消费者，一旦 runtime/scene 迁到
  anchor_set/snapshot/prefetch_set 就删除公开入口，不再维护两套并行语义。

## 6. 迁移验收

- 新 snapshot 可以在没有 asset_set 的情况下创建、传递、并发解析并可比 manager
  活得更久；
- anchor_set 的成员替换只在帧边界发生一次；新 anchor 在旧 anchor 释放前取得，
  旧状态被 reader 持有时不会提前释放；
- manager 在帧中发布新版本后，当前 snapshot 不变；下一帧 pin 才得到新版本；
- 重计算不在 manager/table 锁内；准备失败/未完成时不会发布半更新状态，旧 state
  仍可用；
- prefetch_set 的 URI 由内部 owning anchors 提供 demand；插入后加载完成的资源不会
  因为零 owner 被释放，erase/destroy 释放该 demand 后可按 pending_release 回收；
  prefetch_set 不导出 snapshot，也不固定版本；非托管资源不经过该容器；
- 旧 asset_set 的 URI 消费路径迁移后，新的 URI terminal、bindless anchor_set 两种
  来源都只通过 anchor_set + snapshot 使用内容；loading 界面通过
  `load_handle_type` 观察请求，通过 `stats()` 统计当前资源版本，二者都不读取或
  缓存资源内容。
