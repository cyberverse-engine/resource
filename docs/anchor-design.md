# 资源 anchor、slot 与版本快照设计

> 状态：2026-12-30 设计已对齐；**bindless 与 URI terminal 路径均已实现**：
> `detail::slot`/`detail::slot_table`、`anchor_handle`、`anchor_status`、独立
> `snapshot`、manager 的 bindless create/adopt/publish/query/pin/reap_pending，
> `make_anchor(uri)`（纯绑定，不触发加载）、`spawn_load(uri/span)` 显式加载，
> 以及 slot table 的
> terminal-only commit 发布；`prefetch_set`、`anchor_set` 也已落地（见 §13.7/§14
> 的已勾选项）。`asset_data` 与 legacy 双表已删除，intermediate 输出只在 load
> plan 内流转；公开 `asset_set`/`asset_set::snapshot` 已退役；producer 的
> `shared_owner` 边界、消费侧迁移、terminal/intermediate role 变更与清理策略均已
> 实现。`manager::stats()` 和集合 `stats()` 返回 `anchor_statistics` 值快照，
> 不读取加载状态，也不增加 demand；加载只通过显式 `spawn_load()` 提交。slot 只
> 保存资源身份、owner、当前版本和释放状态，不保存任何加载相关状态。本文其余
> 内容保留契约语义。
>
> 关联：[asset-design.md](asset-design.md)、[manager-design.md](manager-design.md)、
> [load-design.md](load-design.md)。

## 1. 目标与边界

目标是给 resource 库增加一层 source-neutral 的**逻辑资源身份与版本管理**：

- 资源可以在内容存在之前获得稳定的 `anchor_handle`；
- 托管资源（URI/recipe）和 bindless 创建的资源使用同一种 slot、版本发布和 snapshot
  解析方式；
- 消费者通过 `shared_handle<const T>` 固定一个具体内容版本，通过 snapshot 在同一帧内
  固定一批 slot 的版本；
- 当前内容版本的更新不原地修改旧版本，旧版本由仍持有它的 handle、snapshot 或 GPU
  fence lease 保活。

明确不做：

- 不把 resource 变成加载器、GPU 驻留管理器或渲染资源分配器；这些仍由上游 loader、
  manager 和 render-core 负责；
- 不改变 `shared_handle<T>` “拥有并固定一个具体版本”的语义；
- 不把 anchor 状态混入 `shared_handle`、`shared_owner` 或 `view`；
- 不把所有运行时对象都变成 anchor 资源。相机、`view_data`、每帧值、中间 target、
  动态 SRB 等没有稳定逻辑身份或需要原地可变的对象继续使用普通值、`shared_handle`
  或各自的运行时容器；
- 不保留每个 slot 的完整版本历史。slot 只保存当前版本，旧版本靠引用存活。

## 2. Slot：资源身份、来源和当前版本的关系记录

**anchor_handle 与 shared_handle 的关系存放在 slot 中；不存在额外的
anchor → handle 映射表。** 一个 slot 表示一个逻辑资源：

```text
detail::slot
  ├─ 稳定身份（id/generation），anchor_handle 强引用它
  ├─ binding = uri{uri, recipe/manager} | bindless
  ├─ owner 计数 / 硬性 demand
  ├─ current_version = shared_ptr<const shared_owner>
  └─ pending-release 标记和队列链接
```

- 当前版本是类型擦除的 `shared_owner`，而不是类型化的 `shared_handle<T>`；
  `anchor_handle` 和 slot 都是类型擦除的。`snapshot.resolve<T>()` 时再从
  `shared_owner` 的类型 token 构造 `shared_handle<const T>`。
- 一次更新在同一个 slot 上用新的 `shared_owner` 替换 `current_version`。旧版本仍是
  原来的 `shared_owner`，由 snapshot、`shared_handle` 或 GPU lease 保活。
- `binding` 决定由谁更新 slot：
  - `uri`：URI、recipe graph、manager/loader 负责产生版本；只有 terminal
    recipe 的 URI 有持久 slot（见第 6 节）；
  - `bindless`：没有 URI；资源创建者通过 bindless 发布接口发布版本。
- 这里的 `bindless` 只表示 slot 没有 URI 绑定，与 GPU 的 bindless descriptor
  访问模式无关。
- slot 不保存完整创建历史；`kind`/`create_by` 这类资产元数据由 recipe node、URI 或
  slot/source 记录承担，不进入 `shared_owner`/`shared_handle`。

### 2.1 实例位置与持有者

- **slot 实例**由 `detail::slot_table`（内部 table，不是独立的公开资源系统）分配并
  放置。slot 对象在表中的地址稳定，table 通过强引用持有其记录。
- **`resource::manager` 就是公开的 resource context**：它拥有 `detail::slot_table`、
  recipe graph、load coordinator 和 producer registry。当前 runtime 已通过
  `render_runtime::resource_manager_` 持有唯一 manager；首版不新增另一个
  `resource::context` 类型，也不让 context 和 manager 各持有一份版本表。若未来需要
  多个独立资源域，应创建多个 manager（各自拥有一个 table）。
- URI/recipe 加载和 bindless 资源都通过同一个 manager 进入同一张 table：托管资源留在
  recipe graph 中，bindless 资源不进入 graph、也不需要 URI。table 类型独立于 recipe
  graph，使 bindless 资源不需要 URI 身份；但 table 的实例归 manager 所有，避免
  “加载器更新一份版本、bindless 资源更新另一份版本”的旁路。
- **URI 索引**（manager 内的 URI → slot）和 **anchor_handle** 持有 slot 的强引用。
  anchor 的复制/析构驱动 owner/demand 计数；manager/table 的注册、graph 绑定和索引
  引用不是 demand。
- **当前版本**由 slot 持有；被 snapshot、`shared_handle`、view 的 owner 或 GPU
  lease 引用时继续存活。
- **bindless 资源创建者**需要持有创建 slot 时得到的发布能力（可暂称 bindless slot/writer），
  用它发布版本；它不能通过普通消费者持有者的 anchor 身份修改 URI 管理的 slot。
  发布能力的具体句柄、保存位置和公开程度待实现时确定。
- 最后一个 owning `anchor_handle` 释放后，slot 的硬性 demand 结束：
  - terminal URI 的 slot 因 recipe graph 绑定仍可作为资源身份存在；第一版在
    `pending_release` drain 时释放它的 `current_version`（见 §3.4），不保留无 demand
    的内容缓存；
  - bindless slot 没有 URI 绑定，table 可在没有 writer/owner 后回收 slot 记录；
  - 具体版本仍由 snapshot、`shared_handle`、GPU lease 等保持到最后一个引用释放。

管理器和 table 的关系可以概括为：

```text
render_runtime / engine
  └─ resource::manager                 公开 resource context 门面
       ├─ detail::slot_table           内部：全部 slot 和版本切面
       │    └─ detail::slot            绑定、owner/demand、当前版本、释放状态
       ├─ detail::recipe_graph         URI/recipe 拓扑
       ├─ detail::load_coordinator     加载执行与 commit
       └─ detail::producer_registry    producer 实现
```

manager 的 graph 与 slot table 在同一个 manager 内协调；recipe commit 需要在一次
提交边界内更新 graph、发布 terminal 版本，并让后续 snapshot 看到一个完整切面。
bindless 资源只走 slot table 和 bindless 发布入口，不创建 recipe node。

manager 是 slot table 和版本发布服务的拥有者，因此 pin/query/bindless publish 需要
manager 存活。`anchor_handle`、`shared_handle` 和 snapshot 可以作为内存所有者继续
存在，但 manager 销毁后不再提供新的 pin/query/publish；已经取得的 snapshot 和
`shared_handle` 仍可读取其固定版本。

### 2.2 `shared_handle` 不携带资源来源

`shared_handle<const T>` 是“某个具体版本的拥有句柄”，**不表达、也不应该表达**
这个版本来自 URI recipe 还是 bindless 创建：

- 版本可以独立于 slot 存在；同一个 `shared_owner` 可以被多个 slot 在各自版本中
  引用；
- 来源、URI、更新路径和 demand 属于资源身份，属于 slot，不属于版本；
- 需要更新/查询资源状态时，调用方持有 `anchor_handle` 并通过 table 访问 slot；
  只持有 `shared_handle` 的消费者只获得该固定版本，不需要知道来源；
- 不引入 `shared_handle<uri>`/`shared_handle<bindless>` 或带
  “managed” 标记的 handle 变体。

因此第 2 节的 slot 方案同时回答了“anchor 与哪个 shared_handle 关联”和“这个 anchor
是 URI 管理还是 bindless 管理”两个问题：分别对应 slot 的 `current_version` 和
`binding`，而 `shared_handle` 保持纯粹的版本语义。

## 3. 持有者与 snapshot

### 3.1 `shared_handle<const T>` 与 `view<T>`

- `shared_handle<const T>` 是拥有性的、确定版本的唯一消费表达；复制共享同一版本，
  不查询 reload，也不携带 URI、kind 或 binding 分类；
- `view<T>` 仍是非拥有借用，只在当前帧或当前 record 中有效，不能单独延长内容生命；
- `shared_owner` 是低层的类型擦除共享所有者，供 slot 的当前版本、handle、snapshot
  和内部记录复用，不是普通消费入口；
- producer/manager 的类型擦除边界仍需要 `shared_owner` 或最小内部 record：虚
  `producer_base` 不能返回类型化的 `shared_handle<T>`。`kind`、`create_by` 等元数据
  留在 slot/recipe 记录，不进入 handle。

### 3.2 `anchor_handle`

- 类型为 **`anchor_handle`**，不模板化，是对 `detail::slot` 的类型擦除 owning
  handle；它直接持有 slot（或等价的稳定 slot 引用）；
- 可复制、可移动；最后一个 `anchor_handle` 释放后，资源系统才可以结束该 slot 的
  硬性 demand、取消加载并在没有其他引用时回收当前版本/bindless slot；
- 它本身不暴露 `get()`、`operator->()` 或 `const T*`，不能绕过 snapshot 直接取得内容；
- 类型检查在解析时进行：`snapshot.resolve<T>(anchor)` 通过 `shared_owner` 的类型
  token 校验并返回 `shared_handle<const T>`；类型不匹配返回空 handle；
- anchor 不携带“当前是哪一版本”的语义。通过哪个 snapshot 解析，就得到该 snapshot
  固定的版本；同一 anchor 可以同时出现在多个 snapshot 中并解析到不同版本；
- anchor 不承担 GPU fence 延迟释放。frame/record 仍通过具体版本的 handle 和
  `frame::resource_lease` 保证 GPU 工作完成前不销毁内容。

**硬性 demand：** owning `anchor_handle` 本身就是一个硬性 demand。scene::state 持有
anchor 即可要求资源保持需求，不依赖逻辑侧是否提前预测加载成功。

**prefetch 通过容器持有 demand，但不固定版本。** 它表示把任意合法托管 URI 加入
`prefetch_set`（概念名），容器内部为每个 URI 持有一份 owning `anchor_handle`。
加入 URI 只建立真实的 slot owner/demand，不自动加载；调用
`manager::spawn_load()` 才提交请求。从容器 erase 或销毁容器会释放这些 anchor，
最后一个 owner 释放后按 `pending_release` 回收。取消 prefetch 不需要额外的取消
状态或回调。

容器内部的 anchor 不对外作为“使用中的资源”暴露；prefetch 不固定具体版本、不自动
进入 snapshot，也不提供内容的正确性保证。它仍然是调度意图上的 hint，但从保留/
加载的角度是实际的 demand owner。非托管内容没有 resource 系统提供的 prefetch，
由开发者在自己的类中直接持有 anchor/demand 或自行准备。

### 3.3 `snapshot`

- snapshot 是**不可变**的版本集合，由 manager 的 slot table 在帧/刷新边界构造；发布后不能
  再被修改；
- 构造时一次性固定所包含 anchor 对应 slot 的当前版本。随后发生的 publish/reload
  不改变该 snapshot 已经固定的版本；
- `resolve<T>(anchor)` 返回 `shared_handle<const T>`；anchor 不在 snapshot 中、尚未
  有内容或类型不匹配时返回空 handle，不抛异常；
- snapshot 保存固定下来的具体版本内容，能够比 manager 活得更久；
  它不创建新的加载 demand，也不重新解析当前版本；
- 同一帧的所有 view 使用同一个 snapshot，下一帧重新构造 snapshot 才能看到新版本；
- 如需“显式固定旧版本”，它是 snapshot/handle 的选择语义，不是 anchor 的 ready 状态。

实现上需要区分“可写的帧边界构造阶段”和“只读的 snapshot”。如果后续需要 bindless 向
snapshot 注入外部内容，也必须经过构造阶段，不能在 snapshot 发布后被多个 view 并发
修改。bindless 资源的主路径见第 5 节。

### 3.4 引用计数与自动释放

这里有三个不同的生命周期，不能用一个 `shared_ptr` 引用计数代替：

1. **逻辑 owner/demand**：`anchor_handle` 对 slot 的持有，决定资源是否需要加载/
   保留；
2. **slot 记录本身**：由 table、URI 索引、anchor 和内部操作共同持有；
3. **内容版本**：`shared_owner` 的共享所有权，由 slot 当前版本、`shared_handle`、
   snapshot 和 GPU lease 持有。

#### anchor_handle

- `anchor_handle` 持有 slot 的强引用，同时增加 slot 的逻辑 `owner_count`；复制增加，
  移动转移，析构减少。
- `owner_count` 不能直接等于 `shared_ptr<slot>` 的 use_count：table 的注册、URI
  graph 绑定和内部加载操作也可能持有 slot 强引用，但它们不代表使用者的硬性 demand。
- anchor 数量归零表示硬性 demand 结束，触发 slot 进入 `pending_release`；这只是
  “可释放”条件，不意味着立即析构版本。

#### shared_handle 与 snapshot

- `shared_handle` 只持有 `shared_owner`，**不持有 slot，也不增加 slot 的
  owner_count**；它可以比 slot 活得更久，旧版本也因此安全。
- slot 的 `current_version` 自身持有一份 `shared_owner`。版本替换、slot 清空或
  释放时，只是释放 slot 的这一份引用；仍被 `shared_handle`/snapshot/lease 持有的
  版本继续存活，最后一个引用释放时由 `shared_ptr` 正常析构，不需要额外计数。
- snapshot 固定的是版本引用；它不延长 slot 的逻辑 demand，也不阻止 slot 回收。

#### pending_release 策略

第一版采用**延迟一次性释放（deferred once）**：

- 最后一个 anchor owner 释放时，在 table 同步下把 slot 标记为
  `pending_release`，并且只入队一次；重复的 `pending_release` 不再排队。
- slot table 的维护点在安全时机 drain：可以在 manager 的操作末尾 opportunistically
  drain，也可以由 resource context/runtime 在帧边界调用明确的 reap；不需要后台
  线程。维护点必须由拥有 table 的上下文驱动，否则 pending slot 会保留到下一次驱动。
- drain 时再次确认 `owner_count == 0`。如果在 drain 前出现了新的 anchor，取消
  pending 状态，slot 保持/恢复为有 owner；这样可以安全地处理请求与释放的竞态。
- 通过检查后：
  - bindless slot 没有 URI/graph 绑定，从 table 移除其注册引用，并可释放当前版本；
  - terminal URI slot 的 recipe graph 身份仍存在，保留 slot 记录，但释放
    `current_version`（没有硬性 demand 时不保留内容；后续请求重新加载）。是否保留
    无 demand 的版本作为缓存是之后的缓存策略，不影响本节的引用语义；
  - slot 自己持有的 `current_version` 引用被移出后，在没有 snapshot/
    `shared_handle`/lease 的情况下版本会随最后一个引用自动析构。
- 释放当前版本时应在 table 锁外执行共享所有者的销毁；可以先在锁内把
  `shared_ptr` 移入局部变量，再在锁外释放，避免在锁内运行任意资源析构。
- 异步加载完成时必须在 table 中重新确认 slot 的 generation/owner 状态；如果 slot
  已经在 drain 中释放或已经换代，迟到的结果只能被丢弃，不能重新创建
  `current_version`。加载 job 持有强引用不等于持有 demand。
- 最后一批内部引用释放后 slot 记录才真正销毁；slot 的共享引用保证正在进行的
  pin/query/publish 不会看到悬垂对象。若之后改为立即释放策略，只需在计数归零时
  同步执行同一个 drain 逻辑，不改变 anchor/shared_handle 的语义。

slot 的当前版本状态和 `pending_release` 由 table 统一同步；`anchor_handle` 的复制
可以使用原子计数，最后一次递减负责触发 `pending_release`。版本内容自身的
`shared_ptr` 引用计数由标准库原子维护，两者不能混为一个计数。

## 4. 版本表、URI manager 与 terminal recipe

`detail::slot_table` 是 manager 内部的独立组件，支持没有 URI 的 bindless slot；它
不是第二个公开资源系统。URI manager 是托管来源之一，负责 recipe graph、加载、
校验与提交，并把成功提交的 terminal 版本发布到同一张 table 的 slot。一个帧快照
可以同时 pin 由 URI 来源和 bindless 来源产生的版本。

任意合法托管 URI 都通过 manager 的 URI anchor 入口（概念上为
`make_anchor(uri) -> anchor_handle`）取得 owning anchor：同一 URI 对应同一个
稳定 slot，多个 anchor handle 共享该 slot 的 owner/demand 计数。recipe 尚未提交
或当前为 intermediate 时，anchor 仍可存在，但 slot 没有当前版本，也不会触发
load；后续 terminal commit 发布到该 slot 后，已有 anchor 自动观察到版本。
`prefetch_set` 同样接受这种未来 URI。

### 4.1 terminal 才发布内容，anchor slot 可提前存在

按 recipe 定义的 `recipe_role` 决定是否在 slot table 中保留 slot/版本：

- **terminal recipe**：可被公开加载、可被 anchor 引用，加载成功后其输出版本写入
  slot，供后续 load-only/snapshot 使用；terminal 节点即使作为另一个 recipe 的依赖，
  也按 terminal 处理并保存；
- **intermediate recipe**：只作为其他 recipe 的依赖，在正在执行的 load plan 中产生并
  作为 `shared_owner` 传给下游 producer；plan/commit 完成后不发布内容。若调用方
  预先绑定了 anchor，可保留一个 unbound URI slot 作为稳定身份，但不会被加载；
  它仍不能作为 load-only request 的目标；
- 加载器（manager/load coordinator）根据 recipe definition 的 role 决定 commit 时
  发布哪些输出；producer 不需要知道资源最终是否持久化。

由此带来的契约变化和边界：

- 当前实现遵循该规则：`load_nodes` 的 intermediate 结果只在 plan 内流转，
  terminal 结果才发布到 slot table；中间目标可以被 anchor 绑定，但没有当前版本，
  也不能作为公开 load 目标。
- 不存在从 manager 物化 intermediate 依赖的缓存路径，因此后续 plan 需要重新计算
  intermediate 依赖。若 intermediate 值需要跨 plan 复用，应把它声明为 terminal，
  或另行设计不暴露为资源身份的 transient cache；
- terminal 节点的失败/重载沿用 anchor/版本语义：失败的 reload 不替换已经发布的当前
  版本，已有 snapshot 保持旧版本；
- terminal → intermediate / intermediate → terminal 的 role 变更必须显式定义：
  至少不能静默让现有 anchor 指向一个不再更新、也不再可请求的 slot。建议在有 live
  anchor 时拒绝降级；无 owner 时移除 URI slot。升级时创建尚未有内容的 terminal
  slot。精确策略在实现前确认。

## 5. bindless 资源

“bindless 加载”只表示资源由开发者创建或加载，不表示它脱离版本/引用机制。bindless 资源不用
URI/recipe，但使用同一套 slot：

- 创建者通过 manager 的 bindless slot 入口创建一个 `binding = bindless` 的 slot，得到发布能力
  （writer/control）和/或 `anchor_handle`；
- 首次发布把新的 `shared_handle<const T>` 的 `shared_owner` 设为 slot 的当前版本；
  后续 bindless 更新通过同一条发布路径替换 slot 的当前版本；
- 发布只接受该 slot 的 bindless source/writer；URI-bound slot 只能由 manager/loader
  发布，普通 anchor 消费者不能修改它；
- 旧版本不原地修改。snapshot 固定它已经取到的版本；下一帧 snapshot 才取新版本；
- anchor 的 owner 保证身份/current version 的生命周期与硬性 demand；GPU fence 仍由
  具体版本的 handle/lease 负责；
- prefetch/异步 I/O/资源准备由开发者的类完成，resource 库不提供 bindless prefetch。

概念接口如下（名称、发布能力类型和归属在实现时细化）：

```cpp
anchor_handle adopt(shared_handle<const T> initial_content);
anchor_handle create_bindless();  // 可先有身份，尚无当前版本

void publish(anchor_handle anchor, shared_handle<const T> next_content);
```

bindless anchor 不需要 URI，也不需要进入 recipe graph；它仍然需要类型 token 校验，发布
新版本后通过 `anchor_state` 可查询当前是否已有内容，通过 snapshot 解析得到固定版本。

### 5.1 不把 bindless 内容只放在 snapshot 上

曾讨论过“由 snapshot 提供一个设置 anchor → shared_handle 的接口，使该 snapshot
解析到这份内容”。它适合表达**帧内的外部覆盖**，但不应作为 bindless 资源的主机制：

- 如果 bindless 内容只存在于 snapshot，anchor 的硬性 demand 无法保证当前内容在帧间存活；
- `anchor_state` 无法回答 bindless 资源当前是否可用；同一 anchor 的内容来源会分裂为
  “table”和“调用方每帧提供”两套；
- 每个 snapshot 都必须重新提供所有 bindless 绑定，否则内容消失；漏绑是运行期静默失败；
- 一个 snapshot 发布后若还能被设置，会让同一帧内不同 view 看到不同结果，破坏帧内
  一致性；若只允许构造阶段设置，则实际上需要额外的 builder 语义。

因此第一版不提供 snapshot 上的 bindless setter。若未来确实需要“只对某帧生效的外部内容
覆盖”，应新增显式的 snapshot builder/override，限定为外部/帧作用域内容，并在设计
中说明它不参与 anchor 的当前版本、状态和生命周期；不能覆盖托管 anchor 的正常版本。
普通的瞬态对象（只在一帧使用的 target、临时 buffer）直接用 `shared_handle`/`view`
进入帧数据，不需要制造 anchor。

## 6. Producer 边界与数据流

producer 的虚接口不需要 `asset_data`（该类型已退役）。建议的最小边界：

```cpp
// 输入仍带 recipe graph 提供的 kind，供需要区分资源种类的 producer 使用。
struct producer_input {
  std::string name;
  resource::kind kind;
  std::shared_ptr<const shared_owner> value;
};

// 输出版本由 recipe node 的输出 kind 归属；producer 不再返回 asset_data。
using task_type = stdexec::task<std::shared_ptr<const shared_owner>>;
```

- producer 之间、load plan 各波之间只传递 `shared_owner`；需要类型化访问时用
  `shared_handle<const T>{owner}` 或 `shared_owner::cast<T>()`，不恢复 `asset_data`。
- 输入 `kind` 来自 recipe/definition 的依赖声明，不来自 `shared_owner`。现有需要按
  kind 分支的 producer（例如 SRB 的 bindable input、gpu buffer 的 CPU buffer 输入）
  仍能获得它；输入名与 kind 的校验仍由 recipe/load 层负责。
- 输出不再携带 `kind/create_by`。recipe node 的 URI/definition 已确定输出 kind，
  manager 据此决定是否持久化和放入哪个 slot。原先 `load_executor` 对
  `produced->kind()` 的校验因此消失；producer 输出类型/种类由 producer 的契约保证，
  类型不匹配会在类型化读取/解析时表现为空结果。若将来需要重新校验，应增加明确的
  输出类型/契约检查，而不是把 asset_data 元数据重新带回 handle。
- terminal 输出的 `shared_owner` 在 commit 时写入 slot；intermediate 输出只保留在
  plan/执行上下文中，供下游 producer 使用，plan 结束后可释放。snapshot 只覆盖 slot
  中持久化的 terminal/bindless 版本，不包含中间值。

## 7. 状态、失败与线程安全

- `anchor_state` 查询必须线程安全、非阻塞；它只表达资源可用性：invalid 表示
  空/foreign handle，unbound 表示无当前版本，ready 表示有当前版本。逻辑侧查询
  只是观察值，renderer 使用前仍以 snapshot 解析结果为准；
- 等待、加载中、完成、取消和失败都属于加载请求，通过 `load_handle_type` 报告；
  slot、anchor_status 和 anchor 统计类型都不得记录这些状态；
- source ready 与 GPU ready/residency 是两层状态，GPU 层不得伪装成 anchor 状态；
- reload/bindless 更新失败不改变已经固定的 snapshot；若已有当前版本，保留它，不要
  因为一次失败让旧版本立刻不可用；失败只由本次 load handle 报告，
  不得写回 slot；
- owning anchor 存在时，正常路径不会观察到内容被淘汰；“已淘汰/已释放”只可能出现在
  无 owner 的观察路径。如果以后引入弱 anchor 观察，再为它增加对应状态；
- manager/slot table 对 slot 的当前版本替换和 snapshot 构造使用统一同步，使
  一个 snapshot 的固定结果来自同一个版本表切面；snapshot 发布后只读、可复制、可并发
  解析；anchor 的复制和查询可并发。bindless/URI 发布路径只通过 slot 的 source 入口修改
  当前版本，不直接写 snapshot。

## 8. 验收方向

- 加载前获得 anchor；初始无内容，发布后可经 snapshot 解析为正确类型的固定版本；
- 同一 anchor 在旧/new 两个 snapshot 中分别保持旧版本和新版本；旧内容在 snapshot、
  handle 和 GPU lease 释放前不销毁；
- slot 的绑定来源决定更新入口：URI 只能由 manager/loader 发布，bindless 只能由 bindless
  writer 发布；`shared_handle` 本身不携带来源；
- 托管资源失败/reload、bindless 资源多次 publish、最后 owner 释放及 slot 回收符合上述
  语义；
- 最后一个 anchor 释放后 slot 只进入一次 `pending_release`；drain 前重新获得
  anchor 时取消 pending；drain 不重复释放、不在 table 锁内销毁资源；
- `shared_handle`/snapshot 可以比 slot 活得更久；最后一个 `shared_handle` 释放
  只析构对应版本，不影响 slot 的 owner 计数或当前版本；
- anchor 的所有权与硬性 demand 能阻止无人持有的加载/回收，取消和释放遵循统一规则；
- 逻辑侧并发查询与渲染侧 pin/resolve 无数据竞争；snapshot 发布后不可变；
- URI future/terminal recipe（含先 anchor 后 commit）、bindless `adopt`、bindless 先建
  anchor 后发布三条来源路径共享同一套引用和 snapshot 语义；
- intermediate 输出只在 plan 内传递，不发布内容、不可作为公开 load 目标；terminal
  输出持久化并可被后续 snapshot 解析。

## 9. 尚未确认的实现选择

以下不改变上面的核心语义，但需要在实现开始前/中确认：

- table 的最终内部类型名（当前记作 `detail::slot_table`）以及 manager 的 graph/table
  锁与提交顺序；
- bindless slot 发布能力的具体公开形式（独立 writer handle、table API 或二者组合）；
- terminal/intermediate role 变更时 live anchor 的处理策略；
- anchor 身份在进程内是否需要 generation/复用保护，以及 handle 是否可序列化。
