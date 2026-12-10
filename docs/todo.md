# resource 下一阶段架构 TODO：recipe 加载、内容缓存与提交事务

> 状态：**设计讨论结论 + 待实现清单**，不含实现代码。
>
> 命名说明：当前代码中的不可变值类型是 `asset_data`（kind/create_by/legacy int 元数据/impl，**不保存 generation**），每 URI 的内部槽是 `detail::asset_slot`；manager 在 `slots_` 中持有 `shared_ptr<detail::asset_slot>`，其 `data_` 指向当前发布的 `asset_data`。本文以下讨论中的 `instance` 指未来的发布包装概念（若沿用当前命名，就是 terminal `asset_data` + manager 表级 generation epoch），当前代码中不存在 `instance` 类型。
>
> 本文汇总最近几轮关于 recipe graph、`desc::recipe` 创建与序列化、intermediate 缓存、`any_value`、dataflow 锁、manager 大锁与 load-gated commit 的讨论。当前实现仍是设计阶段：已完成 detail 化，公开面只保留 asset/manager、`desc::recipe` 与 `producer_base`。manager 私有持有嵌套 `manager::state`（`detail::recipe_graph` + `detail::asset_slot_set` + 同一把 state mutex）并持有 `detail::producer_registry` 与 manager-owned `detail::load_coordinator`，manager 的 `asset_contains`/`asset_generation`/`asset_use_count` 已改名并转发。recipe graph/definition/load plan 全部 detail；`detail::load_plan` 保存完整 sub graph、pinned asset_data、dirty/load、dependency-first order，并要求每个子图节点有 definition。`detail::load_request`/`load_claims`/`load_job`/`load_coordinator` 与公开 `producer_base`、`detail::producer_registry` 已存在：coordinator 实现 spawn_load 入队、pump 最终图校验与 claims admission、波前 producer 执行、on_job_finished 成功后 graph commit/发布/generation 推进，以及取消与进度；`load_claims::conflicts_with`/`derive_load_claims` 用于 admission；`detail::load_executor` 按依赖深度分波并发执行。desc::recipe 的 helper 类型已释放到 desc namespace，dependencies 为命名 `{name, uri}`，desc::recipe/definition 都带 kind，producer 输入为 `{name, data}`。manager 已实现 `producer_registry` 与 `spawn_upsert_recipe`（desc::recipe → definition、提交 load_request、handle 返回），以及 coordinator 的波前执行、发布与 generation 推进；`manager::acquire` 已接入按需加载（缺数据目标提交 acquire request，已发布目标直接完成），`detail/load_plan_build` 新增 acquire plan 派生，update/acquire 的成功 commit 都会发布。尚未实现 recipe source/priority、JSON adapter/stage、recipe payload、缓存或事务回滚。相关现状见 [resource_model.md](resource_model.md)、[uri.md](uri.md) 以及 [desc/recipe.hpp](../src/cyberverse/resource/desc/recipe.hpp)、[detail/asset_slot_set.hpp](../src/cyberverse/resource/detail/asset_slot_set.hpp)、[detail/recipe_definition.hpp](../src/cyberverse/resource/detail/recipe_definition.hpp)、[detail/recipe_node.hpp](../src/cyberverse/resource/detail/recipe_node.hpp)、[detail/recipe_graph.hpp](../src/cyberverse/resource/detail/recipe_graph.hpp)、[detail/load_plan.hpp](../src/cyberverse/resource/detail/load_plan.hpp)、[detail/load_coordinator.hpp](../src/cyberverse/resource/detail/load_coordinator.hpp)、[producer_base.hpp](../src/cyberverse/resource/producer_base.hpp)、[manager.hpp](../src/cyberverse/resource/manager.hpp)、[asset_set.hpp](../src/cyberverse/resource/asset_set.hpp)。

一句话摘要：**recipe 配置与运行时数据分层；`desc::recipe`/`recipe_source_update` 经 stage 编译成候选子图；recipe hash 已决定不做；revision/generation 是配置/发布身份；中间产物存内容寻址的 `any_value` 全局缓存；subgraph 执行使用 dataflow 锁固定输入/输出值；graph 和 instances 由 manager 大锁在 commit 时原子切换；失败不改变旧 graph/instances，只留下可重试的 hash 化缓存。**

---

## 1. 分层模型与术语

### 1.1 四个层次

| 层 | 主要对象 | 身份 | 生命周期 |
| --- | --- | --- | --- |
| 配置来源 | recipe source（文件/包） | source id + content hash | 随配置更新 |
| 配置图 | recipe graph / snapshot | config epoch + recipe revision | 配置 commit |
| 内容值 | `any_value` / intermediate cache | `(cache_domain, uri)`（recipe hash 不做） | cache pin + TTL/LRU |
| 发布结果 | terminal `asset_data` / manager `asset_slot` | manager generation（表级 epoch）+ recipe hash | 发布、demand lease、`asset_set::snapshot` |

### 1.2 三种身份必须分开

| 身份 | 用途 | 不要用于 |
| --- | --- | --- |
| `recipe_revision` | recipe graph 的配置版本（保存在 `recipe_node`） | cache key（重试/未 commit 时会变） |
| `generation` | manager 已发布 asset_data 表的 epoch（不保存在数据上） | 中间产物、未 commit 数据 |

这是本设计的核心：**hash 表示“这个值是什么”，revision 表示“配置图改到哪一版”，generation 表示“manager 发布到第几个版本”**。

### 1.3 数据流

```text
recipe source / declarations
        │  schema + DAG 校验
        ▼
recipe graph (nodes, dependencies, roles, recipe hash)
        │  subgraph execution
        ▼
any_value (typed, immutable, content-addressed, cacheable)
        │  terminal commit
        ▼
asset_data (legacy int 元数据 + payload；manager generation 是表级 epoch)
        │  manager 大锁内发布
        ▼
asset_slot::data_ / manager published table
```

### 1.4 术语

- **terminal node（完成/入口节点）**：公开可请求的 recipe node，是加载任务的入口；terminal 也可以作为别的 recipe 的 dependency，角色不等于图度数。
- **intermediate node（中间节点）**：只能作为 terminal 求值闭包中的依赖，默认不发布到 manager。
- **any_value**：介于 `instance` 与实际资源之间的不可变、类型擦除值层；不持有 generation，可进入缓存。
- **recipe hash**：一个 recipe 节点及其全部依赖共同构成的稳定内容 hash。
- **dataflow lock**：按 `(uri, value identity)` 对 recipe 数据值做的读/写冲突锁，不是图拓扑锁。
- **load transaction**：一次 subgraph 执行 + graph/instances 提交的单元。
- **manager 大锁**：同时保护 recipe graph 与 published asset_data 表的锁；本文按“一个 `shared_mutex`/事务锁”理解。
- **speculative cache entry**：来自未 commit/已放弃事务、当前没有 pin 的缓存条目，淘汰优先级低于已提交数据。
- **recipe source / source update**：一个配置来源（文件/包）及其完整声明集合；source update 用新声明集合替换旧集合，从而支持删除/重命名/diff。
- **desc::recipe**：公开 recipe 描述；包含 uri_text、kind、role、命名 dependencies、`desc::producer`/`desc::producer_params`；params 为类型擦除值，JSON 编解码需 producer-specific adapter。
- **recipe_definition**：desc::recipe 经过 URI 解析/schema 校验/规范化后的内部定义；持有非拥有 `producer_base*` 和类型擦除 producer 参数。
- **stage / recipe_subgraph**：`stage` 是纯函数式的编译步骤，把 source update 相对 base graph 编译成候选子图；`recipe_subgraph` 是不可变候选数据，不修改当前 graph。
- **producer / loader**：把 recipe 参数变成 `any_value` 的实现；producer id/version 进入 recipe hash，具体参数由注册方校验。

---

## 2. recipe hash 契约

### 2.1 目标

用 hash 代替 revision 做 cache key，让失败 commit 的中间产物也能被后续重试复用，并避免 provisional revision/空洞问题。前提是 hash 必须是**内容身份**。

### 2.2 建议的 node hash

```text
body_hash = H(
  recipe schema/format version,
  canonical recipe body,
  producer/loader identity + version,
  external source fingerprints (if any),
  environment fingerprint (if output depends on it)
)

node_hash = H(
  body_hash,
  uri,
  sorted( (dependency uri, dependency node_hash) ),
  dependency edge metadata（若未来引入 label/port）
)
```

要点：

- **传递闭包**：依赖使用 dependency 的 node_hash，不是 revision；图是 DAG，可自底向上计算并缓存。
- **规范化**：dependency 集合按 URI 排序；body 使用稳定的序列化格式；不要依赖 unordered 容器遍历顺序。
- **URI 身份**：cache key 至少是 `(cache_domain, uri, node_hash)`；建议 node_hash 本身也包含 URI，避免不同资源身份共享同一内容身份。
- **代码/格式版本**：schema 版本、loader/producer 实现版本、序列化格式版本必须进入 hash；升级后不能误用旧缓存。
- **外部源**：如果 loader 读取不在依赖图中的可变文件/网络数据，必须把 source content hash 纳入 recipe hash，或要求源数据不可变并在 recipe 更新时显式 bump；否则缓存和“输入固定”推论都会失效。
- **设备环境**：如果产物依赖 GPU/驱动/OS/架构（例如压缩纹理、烘焙结果），持久化缓存必须包含环境指纹；纯进程内缓存可以使用进程级常量版本。
- **确定性**：同一 hash 必须对应同一逻辑产物。随机数、时间、外部可变状态要么进入 hash，要么禁用缓存。

### 2.3 碰撞与 hash 算法

- 不允许用 64-bit hash 作为唯一正确性 key 还假设绝对无碰撞。
- 建议至少 128-bit；重要场景用 256-bit。
- 可选做法：cache 条目同时保存完整 canonical fingerprint；命中时校验，碰撞则 miss 并记录诊断。
- hash 算法要固定并版本化；更换算法需要通过 schema/hash version 改变 key。

### 2.4 hash 与 revision

- hash 不随 commit 顺序变化；失败事务重试仍能得到相同 hash。
- revision 只在成功 commit 时分配；失败事务不消耗 graph revision。
- generation 只在 terminal instance commit 时分配。
- 执行期间 cache key、dataflow lock、any_value 身份全部使用 hash；不依赖 provisional revision。

### 2.5 当前未实现

- recipe node 目前只有 uri + dependencies/dependents，没有 revision/hash、body/producer/external source；hash 需要 recipe payload 落地后才能完整定义。
- manual asset 没有 recipe hash；其 value identity 需要单独契约（见 §4.5）。
- hash 的 canonical serialization、算法和版本字符串尚未定义。

---

## 3. recipe 创建：desc::recipe、序列化与候选子图

### 3.1 建议的分层

recipe 创建建议拆成四层，而不是让 JSON/DTO 直接进入 graph：

```text
recipe_source_update / desc::recipe        // 公开 recipe 描述；params 类型擦除
        │ parse + schema validation + canonicalization
        ▼
recipe_definition / recipe_node_desc      // 核心内部表示：uri 已解析、producer 指针已解析、参数已类型擦除
        │ stage against base graph snapshot
        ▼
recipe_subgraph                           // 不可变候选子图；不修改当前 graph
        │ execution
        ▼
transaction commit                        // graph delta + terminal instances
```

原则：

- `desc::recipe` 是**输入 DTO**，可以被序列化/反序列化，但不应该原样存进 recipe graph。
- graph 内部存 `recipe_definition`/candidate node：`resource::uri`、kind、role、命名依赖、非拥有 producer 指针、producer 描述、recipe hash 等。
- `stage` 是**纯函数式编译步骤**：只读 base graph snapshot，返回 `recipe_subgraph` 候选；不原地修改 graph。
- 真正的 graph/instances 修改发生在 execution 成功后的 manager 大锁 commit 事务中。
- 解析/校验/stage 失败、执行失败、取消都不会留下半更新的 graph。

### 3.2 `desc::recipe` 类型族

> 当前实现（最小集）：`desc::recipe` 已有 `uri_text`、显式 `kind`、`role`、命名依赖 `vector<desc::recipe_dependency{name, uri}>`、`desc::producer{id, version, producer_params}`；`producer_params` 是无 RTTI 的 `shared_ptr<const void>` 类型擦除值，分为 empty/decoded/source 三态（source = `desc::recipe_format` + 自包含文本，`from_source()` 暂存，format/text 私有）；source 在 `manager::make_recipe_definition()` 中经 `producer_registry::bind_params()` 交给 producer 的 `load_params()`，由 `desc::params_decoder<T>` 解码；adapter 不依赖 producer registry。JSON adapter（`desc/format/json/recipe_json`）与可选 decoder/JSON target 已实现。尚无下文的 source/cache/weight/declaration_path 字段；`recipe_source`、priority、recipe hash/revision 身份、source update 均未实现。

建议的类型族（命名可调整）：

```text
enum class recipe_role : uint8_t { intermediate, terminal };
enum class recipe_cache_policy : uint8_t { none, normal, expensive };

structure desc::producer {
  std::string id;
  std::uint32_t version = 1;
  producer_params params;                     // 类型擦除，无 RTTI
}

structure desc::recipe {
  // wire 层可用 std::string uri_text；核心层解析为 resource::uri
  std::string uri_text;
  resource::kind kind = undefined;
  recipe_role role = intermediate;
  std::vector<desc::recipe_dependency> dependencies; // {producer input name, URI text}
  desc::producer producer;
  recipe_cache_policy cache_policy = normal;
  std::uint64_t weight_hint = 0;           // cache 字节淘汰估算
  std::string declaration_path;            // 可选，仅用于诊断
}

structure recipe_source_update {
  std::string source_id;                   // 规范化路径/包 id
  std::string content_hash;                // 文件内容 hash，用于并发校验
  std::uint32_t schema_version = 1;
  bool removed = false;                    // 整个 source 被删除
  std::vector<desc::recipe> recipes;        // 必须能表示该 source 的完整新建/修改/删除集合
}

structure recipe_batch {
  std::uint64_t base_epoch = 0;            // 基于哪个 graph epoch 做 stage
  std::vector<recipe_source_update> sources;
}
```

字段语义：

- `uri_text` 是 asset 身份；同一个 URI 同时只能有一个 owner source。
- wire 层使用字符串，核心层解析为 `resource::uri`；解析失败必须带 source/JSON path 诊断。
- `role` 决定公开可请求性；terminal 也可以作为其他 recipe 的 dependency。role 不参与 value hash。
- `dependencies` 目前只允许指向其他 recipe URI；不支持 manual asset/外部资源作为图依赖。依赖集合按 URI 排序后参与 node hash。
- `cache_policy`/`weight_hint` 不参与 value hash，只影响缓存策略/权重。
- `declaration_path` 只用于错误定位，不参与 identity/hash。
- `source_id` 是单 owner 的依据；一个 recipe URI 跨 source 重复声明应报 owner_conflict。
- `source_update` 采用**完整声明集合替换**语义：更新一个 source 时，新 recipes 中不存在的旧 URI 即被删除；`removed = true` 表示 source 整体删除。
- 如果需要支持 multi-source overlay，必须显式引入 layer/overlay 和合并规则；第一版建议保持单 owner。

当前 graph 的边已有 producer 输入 `name` 标签；`desc::recipe.dependencies` 使用 `{name, uri}`，`recipe_definition` 和 graph adjacency 都保留该 name。未来若需要 port 语义或同一 URI 多 name，需要扩展边/依赖结构。

### 3.3 JSON 序列化与 Boost.JSON 边界

建议把 Boost.JSON 放在**独立 adapter**，而不是让 resource 核心 API 依赖 Boost：

```text
cyberverse/resource/desc/recipe.hpp     // 公开 recipe 描述（params 类型擦除，不依赖 Boost）
cyberverse/resource/desc/format.hpp   // 格式 enum
cyberverse/resource/desc/format_error.hpp  // typed decode 错误码
cyberverse/resource/desc/format_decoder.hpp  // 可选 Boost.Describe decoder
cyberverse/resource/detail/recipe_definition.hpp  // 内部 definition 类型
cyberverse/resource/desc/format/recipe_import.hpp  // 共享 recipe 诊断
cyberverse/resource/desc/format/json/json_reader.hpp  // params reader
cyberverse/resource/desc/format/json/recipe_json.hpp  // 可选 JSON importer
```

建议：

- 核心 `desc::recipe` 使用普通 C++ 值类型；producer params 分为 empty/decoded/source 三态：decoded 是程序化构造的 typed 值，source 是 adapter 通过 `desc::producer_params::from_source(format, text)` 原样保存的自包含文本 + 格式标签。source 不携带 wire 库类型，adapter 只做结构解析与文本暂存，不查 producer registry。
- 解码只发生在 `desc::recipe` → `recipe_definition` 转换：`manager::make_recipe_definition()` 按 id 解析 producer 一次，再经 `producer_registry::bind_params()` 调用 producer 的 `load_params(version, const producer_params&)`；producer 用 `desc::params_decoder<T>` 完成 typed 解码。definition 只保存 decoded params，并拒绝 source。`load_params()` 返回 `std::expected<std::shared_ptr<const void>, std::error_code>`，可预期错误码原样透传到 handle；抛异常视为实现缺陷，兜底为 `invalid_argument`。
- `recipe_json` adapter 负责 `boost::json` ↔ `desc::recipe`、schema 校验与诊断；它不依赖 manager/registry，可独立测试。adapter 位于 `desc/format/json/`，共享诊断在 `desc/format/recipe_import.hpp`；json reader 位于 `desc/format/json/json_reader.hpp`。
- 这样不需要 typed decoding/import 的消费者不会拉入 Boost；Boost 的 `value`/`object`/`boost::system::error_code` 不进入核心 API。
- 直接让 `desc::recipe` 持有 `boost::json::value` 的方案已否决：需要把 Boost 作为 resource 的公共依赖，并把 wire 类型塞进核心数据模型。
- 已定：typed decoding 基于 Boost.Describe（public 成员，缺失字段保留默认值，未知字段拒绝）；`desc::params_decoder<T>{}.decode` 只做格式分派，`decode_value(reader, value)` 是库/生产者可特化的策略点；字符串枚举、数字范围检查、vector/map/optional/string 已内建。格式开关是全局构建配置（`desc/format_config.hpp`），未启用的格式返回 `unsupported_format`。

JSON 结构示例：

```json
{
  "schema": 1,
  "recipes": [
    {
      "uri": "@texture/cyberverse-engine/albedo",
      "role": "terminal",
      "dependencies": ["@image/cyberverse-engine/albedo_source"],
      "producer": {
        "id": "texture.decode",
        "version": 1,
        "params": {
          "format": "srgb8",
          "generate_mips": true
        }
      },
      "cache": {
        "policy": "normal",
        "weight_bytes": 4194304
      }
    }
  ]
}
```

source_id/content_hash 通常由读取文件的外层 batch 提供，不写进每个 recipe；如果文件需要自描述，也可以带 source 字段，但要与外部 source 身份校验一致。

解析/错误：

- `boost::json::parse` 使用 error_code 版本，不用异常驱动普通配置错误。
- 诊断建议包含：code、source_id、recipe uri（如已解析）、JSON pointer/字段路径、message。
- 建议返回**诊断列表**而不是遇到第一个错误就抛异常；整个 source/batch 仍是 all-or-none。
- 不建议复用 `resource::errc`（它只表示 URI 注册错误）；新增 recipe import 错误类型/错误码。
- 需要限制文件大小、嵌套深度、超大数组、重复 JSON key、NaN/Infinity 等。

canonicalization/hash 输入：

- 不要 hash 原始文件字节；hash 解析后的规范化 recipe 内容。
- JSON object key 必须排序；dependencies 数组按 URI 排序；数字/布尔/null 的编码必须稳定。
- `source_id`、文件路径、空白、注释、cache policy/weight、declaration_path 不进入 value hash。
- `schema_version`、producer id/version、规范化 params、依赖 hash、URI 进入 recipe hash。
- canonicalization 必须由唯一实现（adapter 或核心 canonical writer）提供，避免 graph 和 cache 算出不同 hash。
- 重复 JSON key：Boost.JSON DOM 解析把重复 key 折叠为最后一个值，当前 importer 没有检测；已记录 TODO，需要在 schema 要求拒绝时加 SAX/重复 key 检查。

producer params 的表示方案：

1. **两阶段绑定（当前选择）**：`producer_params` 是无 RTTI 的 `shared_ptr<const void>` 类型擦除槽，外加 empty/decoded/source 状态；程序化构造走 decoded，wire adapter 走 `from_source(format, text)`；`manager::make_recipe_definition()` 中的 `producer_registry::bind_params()` 是唯一解码点；producer 的 `load_params(version, const producer_params&)` 通过 `desc::params_decoder<T>`（Boost.Describe）解码，返回 `std::expected<std::shared_ptr<const void>, std::error_code>`，错误码透传到 handle。
2. **核心直接保存 `boost::json::value`**：已否决；把 Boost 带入核心公共 API/ABI，且没有消除“何时解码”的问题。
3. **独立 wire DTO**：`recipe_wire` + bind 到 `desc::recipe`；分层更严格，但多一套公开类型，与“`desc::recipe` 是唯一公开 recipe 描述”冲突；暂不采用。

graph 只做结构/schema 校验，具体参数由 producer 的 `load_params()`/validator 负责。

### 3.4 `recipe_graph` 的 stage 接口与候选子图

> 当前实现（最小集）：`detail::recipe_graph` 是单一内部类型，同时表示 committed graph 与候选快照（`unique_ptr<const recipe_graph>`），提供 URI 级 add_node/add_dependency/remove_dependency/contains/find/size/edge_count/for_each_node；没有 revision、external 依赖或 validate。`erase_node` 只有声明、未实现；`build_sub_graph` 返回 owned graph，`merge_sub_graph` 已实现。下文的 base snapshot/status/affected_uris/changed_terminals/hashes 与 `stage` 仍是未来设计。

建议接口形状：

```text
recipe_graph::stage(
  const recipe_graph_snapshot& base,
  std::span<const recipe_source_update> updates,
  const producer_validator* validator = nullptr
) -> expected<recipe_subgraph, recipe_import_errors>
```

- `stage` 是纯函数/无副作用：只读 base snapshot，不改当前 graph。
- 失败返回诊断；graph/instances 不变。
- `producer_validator` 可选：stage 时校验 producer id/version/params schema；不提供时只做结构校验，参数错误留到执行阶段。
- `base` 可以是 shared_ptr<const recipe_graph_snapshot>；stage 结果持有它，保证后续 execution/commit 有稳定基准。

`recipe_subgraph` 建议包含：

```text
recipe_subgraph {
  config_epoch base_epoch
  shared_ptr<const recipe_graph_snapshot> base
  nodes: [
    uri,
    role,
    dependencies(uri + hash),
    recipe_definition,
    status: new | modified | unchanged
  ]
  edges
  removed_uris
  affected_uris              // graph write set：变更节点 + transitive dependents
  changed_terminals          // 可能因本次变更而 stale 的 terminal
  diagnostics/warnings
}
```

需要区分两个集合：

- **graph delta / write set**：source update 改动的节点 + 全部 transitive dependents；这些节点的 revision/recipe hash 会变化。
- **execution closure**：本次要加载的 terminal 及其 transitive dependencies；由调用方用 terminal 列表从 candidate/base snapshot 派生。

建议再提供一个派生接口：

```text
recipe_execution_plan recipe_subgraph::plan_for(span<const uri> terminals)
```

返回：

- terminal roots；
- dependency-first 执行顺序/DAG；
- read set/write set（`(uri, hash)`）；
- 需要 pin 的 cache key；
- 需要捕获的输入 any_value/instance 引用。

stage 的候选数据必须足以构建 execution plan 和 commit；commit 不重新从原始 desc 推断。

不建议让 `recipe_graph::stage` 直接 commit。commit 只由 manager 事务在 execution 成功后调用（可以在内部实现中调用 graph 的 apply/commit），并持有 manager 大锁。

### 3.5 时序与线程位置

```text
1. IO/parse：读取 source 文件，解析成 recipe_source_update/desc::recipe
2. 规范化/转换：URI 解析、schema 校验、canonical body、body hash
3. stage：基于 base snapshot，diff source ownership、解析依赖、
   计算传递 node hash、校验 DAG/role/owner，产出 recipe_subgraph
4. 选择 terminal roots，派生 execution plan/read-write set/cache keys
5. dataflow 锁 + cache pin + 输入 any_value 捕获
6. 构建并执行 execution graph
7. 成功后在 manager 大锁内 commit graph delta + terminal instances
8. 释放锁/pins；失败则丢弃 candidate，graph/instances 不变
```

线程/时序建议：

- 文件 IO/JSON 解析可以在 IO 线程执行；不要持 manager 大锁做解析。
- stage 建议串行化在 recipe coordinator/strand 中（或者用 base epoch + 乐观校验），但不应该阻塞等待长时间执行持有的 dataflow 锁。
- execution 可以异步执行；dataflow 锁保护它的输入/输出 hash。
- commit 才拿 manager 大锁；之前的所有步骤都不应持有大锁等待 IO/锁。
- source update 带 base_epoch/content_hash；如果 base 已变化或源文件在解析期间被修改，拒绝并重试/rebase。
- stage 失败、执行失败、取消都不修改 graph/instances。

### 3.6 校验与错误边界

**解析层**

- JSON 语法、schema 版本、字段类型、未知字段策略；
- URI 文本合法性与 kind 匹配；
- 重复 URI/重复依赖；
- producer id/version 是否存在（可选）；
- 大小/嵌套/数字限制。

**stage 层**

- source ownership 冲突；
- source 删除后是否有其他 recipe 依赖其节点（dangling dependency）；
- 新依赖是否能在 base graph 或本 batch 中解析；
- DAG 无环；
- role/terminal 规则；
- node hash 计算；
- graph write set/transitive dependents；
- producer-specific schema（如果提供 validator）。

**执行层**

- producer/loader 实际加载失败；
- 外部数据源失败；
- execution graph 构建失败；
- 运行时才发现的参数错误（如果 stage 未校验 producer）。

建议尽量把可静态发现的问题前移到 stage；执行失败保留为 runtime failure。未执行节点的 recipe 仍可能只经过 stage/结构校验，这与之前确定的 gated 范围一致。

### 3.7 与前面架构的衔接

- **recipe hash**：stage 时根据 desc + dependency hashes 计算；commit 后 graph 节点保留该 hash；cache/dataflow 使用它。
- **any_value**：execution 产出 any_value；desc::recipe 本身不进入 any_value。
- **cache**：中间产物 cache key 来自 `(uri, node_hash)`；desc::recipe 不参与 cache 命中判断，只有 hash 参与。
- **dataflow 锁**：stage 输出 hash/read-write set；execution 前按 `(uri, hash)` 加锁。
- **gated commit**：stage 候选在 execution 成功后才 commit；失败不影响当前 graph。
- **revision/generation**：graph node revision 在 commit 时分配；terminal instance generation 在 commit 时分配；desc::recipe/stage 不分配 revision。
- **source 删除**：由 source update 的完整声明集合推导；commit 时移除节点、更新依赖；正在使用的旧 instance 保持 last-known-good。
- **未执行节点**：其 recipe 变更可以随 batch commit；之后加载失败是普通失败（gated 范围决定）。
- **manual asset**：当前依赖只允许 recipe 节点；manual asset 的 value identity 仍待定。
- **dependency name**：当前已用 name 区分 producer 输入；若需要 port/通道语义或同一 URI 多 name，需要扩展 desc::recipe、definition 与 graph edge。

### 3.8 本部分待定问题

1. **Boost 依赖边界**：已定：核心/`desc::recipe` 不持有 `boost::json` 类型；可选 `format_decoder` 使用 Boost.Describe，`format_json`/`recipe_json` 使用 Boost.JSON，核心 target 不链接 Boost。
2. **producer params 类型**：已定：无 RTTI 类型擦除 + empty/decoded/source 三态；graph/definition 只保存 decoded；`from_source(format, text)` 暂存，producer 的 `load_params(version, const producer_params&)` 通过 `desc::params_decoder<T>` 解码，format/text 私有。
3. **URI 表示**：wire 层用字符串、核心层解析为 `resource::uri`；转换失败的诊断要保留 JSON path。
4. **stage 输入粒度**：单个 `desc::recipe`、source update、batch，还是三者都支持；建议以 source/batch 为主，因为需要 ownership/removal 语义。
5. **`recipe_subgraph` 输出粒度**：只包含变更节点，还是同时包含完整 execution closure；建议分开表达 graph delta 与 execution plan/read-write set。
6. **source 删除/重命名**：重命名 source 但 recipe 内容相同是否算 ownership transfer 而不 bump hash/revision；建议按内容 hash 判断。
7. **重复 URI / 多 source 声明**：保持单 owner、冲突失败，还是引入 overlay；建议先单 owner。
8. **dependency name/port**：当前边已有 name；若 producer 需要端口/通道语义或同一 URI 多 name，需要扩展 dependency 结构。
9. **stage 阶段的 producer 校验**：是否要求 producer 注册表可用；如果不校验，未执行节点会带着未知 producer 进入 graph。
10. **错误模型**：新增 `recipe_errc`/诊断类型，还是复用现有 `errc`；建议独立，保留 URI 错误码不变。
11. **公共 API**：当前决定只 `desc::recipe` 公开，recipe graph/definition/subgraph/load 全部 detail；manager 不暴露 recipe graph，未来是否需要 `manager::stage_recipes`/`recipe_registry` 接口再评估。
12. **schema 版本迁移**：schema 版本升级策略、旧字段处理、未知字段拒绝/忽略。
13. **canonicalization 细节**：JSON 数字/对象顺序/重复 key 的规范化规则必须在 adapter 中固定，否则 node hash 不稳定。

## 4. `any_value` 与 `instance` 分层

### 4.1 已确认决策

- commit 之前，所有 recipe 产物都是 `any_value`。
- intermediate 不发布、不持有 generation。
- terminal 在 commit 时才把对应 `any_value` 封装成 `instance`，同时写入 generation 和 recipe_revision。
- `any_value` 是 `instance` 与实际真实资源之间的一层抽象。

### 4.2 建议的 `any_value`

```text
any_value {
  kind
  shared_ptr<const void> payload      // 类型擦除的不可变数据
  weight_bytes                        // cache 字节预算
}
```

- 提供与 `instance` 类似的 kind-checked `cast<K>()`。
- 不可变；生产完成后不再修改。
- 不持有 generation；不要求 `create_kind`；可带 recipe_revision 仅用于诊断/可选，不作为 cache key。
- 数据所有权通过 `shared_ptr` 共享；cache、execution graph、最终 instance 可以共享同一 payload。
- `weight_bytes` 是字节淘汰的必要条件；没有权重就无法做真正的字节预算。

### 4.3 建议的 `instance`

```text
instance {
  kind
  create_kind
  recipe_revision
  generation
  shared_ptr<const any_value> value   // 或共享 payload
}
```

- `instance` 是**发布包装**，只增加 publication metadata；不复制底层数据。
- 已发布 instance 不可变；generation/recipe_revision 在发布前确定。
- `cast<K>()` 转发到 any_value 的 payload。
- terminal any_value 被缓存时，提交只需要构造一个轻量 wrapper，不重新计算/复制资源。

### 4.4 generation 在 commit 时才赋值

已确认：generation 是 manager 管理“已发布 instance 版本”的机制，只有 terminal instance 在 commit 时获得它。

需要解决实现层面的一个细节：

- `instance` 的 generation 是构造参数；如果 commit 时才分配 generation，要么在 manager 大锁内创建 wrapper，要么预先构造 wrapper shell（payload + metadata 已就绪，generation 字段待 stamp）。
- 推荐：**commit 前预分配/预构造 wrapper shell；manager 唯一锁内只做 generation/revision stamp 和发布**。这样：
  - commit 路径不分配内存，避免分配失败导致半提交；
  - generation 在发布前写入，发布后不可变；
  - 如果必须在锁内构造，必须先构造全部 wrapper、全部成功后才交换 graph/instances，并且 generation 计数只在全部成功后推进。
- 批量 terminal：在大锁内按顺序分配唯一 generation；asset_set 的可见性由大锁保证。

### 4.5 manual asset 的 value identity

dataflow 锁、cache、`any_value` 身份的讨论主要基于 recipe hash；manual asset 没有这个 hash。需要补契约：

- 为 manual asset 提供一个稳定 content hash/version token；或
- 把 manual instance 的 generation 作为 value identity（安全但偏保守，内容相同也会被视为不同版本）；或
- 要求 manual asset 在进程内不可变，并分配稳定的 value id。

如果没有这个身份，manual dependency 的 dataflow 冲突和缓存复用无法正确判断。

### 4.6 terminal 与 intermediate 双角色

- 一个节点既可以是 terminal，也可以是其他 recipe 的 dependency。
- 如果它已有满足当前 hash 的已发布 instance，依赖方可以直接复用其 any_value/instance，不应隐式增加 demand。
- 如果它尚未发布，则作为 execution closure 中的 transient any_value 求值。
- 如果后续需要发布同一 any_value，commit 时新建 wrapper/generation；不要修改已有 any_value。

### 4.7 当前未实现

- 当前只有 `asset_data`（kind/create_by/legacy int 元数据/impl，无 generation），没有 `any_value`，也没有 hash/weight/typed cast 的中间值层。
- 需要决定 `any_value` 是公开类型还是 detail/内部类型；若 loader/producer 由外部模块实现，可能需要公开一部分。

---

## 5. intermediate 缓存

### 5.1 已确认决策

- 使用一个全局 cache。
- 发起 recipe update/load 请求后（无论是否已经开始加载）就 pin 住该请求闭包中的 intermediate URI/value。
- 未 commit 的中间产物也写入 cache；失败 commit 可以重试并复用此前成功算出的中间产物。
- 如果后续放弃加载，`pin = 0`，由 TTL 和实际内存压力淘汰。
- 缓存 key 必须带 recipe hash（节点及其全部依赖构成的 hash），不能只用 revision。
- 中间产物不发布、没有 generation。

### 5.2 cache 范围与 key

- cache domain：如果只有一个 manager，可以是单 domain；多 manager/多 graph 时必须加 graph/manager 身份，避免 revision/hash 域混淆。
- key：`(cache_domain, uri)`；不使用 recipe_hash。
- value：`shared_ptr<const any_value>`。
- 条目额外元数据：weight、pin count、state、created/last-access、speculative/committed hint。
- terminal 已发布 instance 由 manager 拥有；cache 可以持有同一 any_value，但不应复制 payload。

### 5.3 数据结构建议

```text
cache_entry {
  uri
  shared_ptr<const any_value> value
  weight_bytes
  atomic<uint32_t> pin_count
  state: empty | computing | ready | failed
  last_access
  created
  speculative/committed hint
}
```

- sharded hash map（按 key hash 分片），每片独立 mutex + LRU；全局字节计数用 atomic。
- 不用单把全局大锁覆盖所有查找/插入；如果规模很小可先用单锁，但接口要为分片留余地。
- 计算在锁外执行；`get_or_compute` 在片内建立 `computing` future，其他请求等待同一 future，避免重复计算。
- 失败不长期缓存失败结果；允许立即/短 TTL 后重试。

### 5.4 pin 生命周期

- 请求创建时，根据 candidate/current graph 计算闭包，每个 intermediate key 做 `pin`。
- pin 的对象是 `(uri, hash)`，不是单纯 URI；同一 URI 的旧/新 hash 是两个不同值。
- 如果 key 尚无条目，pin 可以创建“interest/pin 占位”，确保之后计算出的条目不会被立即淘汰。
- pin 用 RAII token；请求成功、失败、取消、超时、被合并/替代时都必须释放。
- queued pin 可能长期占用内存；建议：
  - queued pin 有超时/配额；
  - 真正开始执行时重新 pin；
  - 如果 candidate/graph 变化导致 hash 改变，释放旧 pin 并重新计算/绑定。
- pin_count > 0 的条目不会被 LRU/TTL 淘汰。
- pinned 条目总量超过 byte budget 时，允许软超限，同时拒绝新的 cache 插入；不要强行淘汰 pinned 条目。

### 5.5 字节大小淘汰

“按字节淘汰”需要每个条目的 weight：

- 优先由 producer/loader 在构造 any_value 时提供 `weight_bytes`；
- 或按 resource kind 注册 size estimator；
- 未知类型使用保守估计，并限制可缓存比例；
- entry 权重包含 map/LRU 节点开销；
- 共享 payload 只计算一次，避免 cache/instance 双重计数。

策略建议：

```text
soft_budget: 超过后开始后台/懒淘汰
hard_budget: 超过后拒绝新 cache 插入（计算仍继续）
```

淘汰时按权重释放，而不是按条目数。

### 5.6 LRU + TTL

建议主策略是 **LRU + 字节预算**，TTL 是辅助：

- LRU 负责内存上限；
- TTL 使用 `last_access + idle_timeout`，负责清理长期不用的条目；
- TTL 不负责正确性；正确性由 hash key 保证；
- 过期且非 pinned 的条目优先淘汰；
- 不要在每条目上创建 timer；懒扫描或低频维护；
- pinned 条目即使过期也不淘汰，等 unpin 后再按 TTL/压力处理。

### 5.7 speculative / abandoned cache entries

- 失败事务或放弃的加载留下的条目，pin=0 后成为 speculative/unreachable。
- 建议淘汰优先级：过期非 pinned → speculative → 普通 LRU。
- 可选记录 `speculative`/`committed` 提示：来自未 commit 事务的条目优先清理；但这不作为正确性条件。
- 如果当前 graph 已经不再引用某 hash，可以通过“active hash set”辅助标记不可达，但不要强制立即删除，因为重试可能仍需要。

### 5.8 并发与 in-flight

- 同一 `(uri, hash)` 只允许一个计算者；其他请求等待同一 future。
- 计算期间不持 cache 分片锁。
- 计算失败：通知等待者，条目移除/短 TTL；等待者可以选择重试。
- 计算成功：插入 ready entry；如果计算期间 pin 已被全部释放，可以插入后立即允许淘汰，或按策略拒绝插入。
- 等待者取消不一定要取消计算；如果所有等待者取消，可选取消计算。
- 并发 cache 操作与 manager 大锁不能形成环：cache 分片锁只做短暂操作，计算/发布不持分片锁；不要持有 manager 大锁时等待 cache 计算。

### 5.9 cache 与事务/commit

- hash 内容寻址使未 commit 条目也可以安全写 cache；失败重试时 hash 相同可复用。
- commit 成功不需要“promote key”，因为 key 已经是最终内容身份。
- 失败事务不消耗 revision/generation；cache 条目保留，pin 释放后按 TTL/压力清理。
- terminal any_value 被 cache 持有时，commit wrapper 共享 payload；cache 淘汰不影响已发布 instance。

### 5.10 cache 指标与可观测性

建议记录：

- hit/miss/in-flight-wait 次数；
- 总字节、pinned 字节、speculative 字节；
- eviction 次数/字节、TTL 清理次数；
- 计算平均耗时、缓存命中的节省估算；
- pin 超时/被放弃计数；
- 损坏/hash 碰撞校验失败次数（如果做完整 fingerprint 校验）。

---

## 6. terminal / intermediate 规则

- 角色显式声明为 terminal 或 intermediate；不要用“是否有 dependent”推断。
- 公开 `manager::acquire` / `asset_set::acquire` 只接受 terminal；intermediate 请求返回明确失败。
- terminal 可以作为其他 recipe 的 dependency；复用规则：
  - 已有满足当前 hash/版本且已发布的 terminal instance → 直接复用 any_value/instance；
  - 未发布 → 在本次 closure 中作为 transient any_value 求值；
  - 不因依赖关系隐式给 terminal 增加 demand 或发布。
- 所有被求值节点都 materialize `any_value`；只有 terminal 在 commit 时包装 `instance` 并发布。
- intermediate 默认只存在于请求/事务的 closure 和全局 cache；不进入 manager asset 表。
- 如果中间产物需要持久化，作为单独的 cache 策略（可选磁盘 cache），不要混入 asset 语义。
- terminal 角色变化属于 graph metadata；由于可能改变公开可请求性，应走 graph commit 全局锁；如果 role 不影响 value，不进入 recipe hash。

---

## 7. dataflow 锁协议

### 7.1 已确认语义

- graph commit 使用全局锁。
- 一个 subgraph 开始执行后，后续新请求如果覆盖 subgraph 中任意节点且 hash 不同（即会写不同的值），必须串行等待。
- 后续请求不能依赖当前正在执行 subgraph 的任何写节点；这是 dataflow 顺序要求，否则并行执行会产生依赖倒置/读到未提交值。
- subgraph 执行期间，它的所有依赖节点数据固定不变。
- 这些规则解决 `shared_ptr` 只保证生命周期、不保证版本一致的问题。

### 7.2 读/写集合

事务 T：

```text
T.read  = {(uri, hash)}   // 执行消费的输入值（依赖闭包、已发布 terminal、manual value）
T.write = {(uri, hash)}   // 执行会产生/缓存/提交的节点值（intermediate + terminal）
```

注意：

- write set 包含 intermediate，不只是 terminal；否则其他请求可能读取正在计算、尚未提交的中间产物。
- recipe graph 更新如果改变节点 value hash，也必须作为 writer 参与；否则运行中的事务使用的 hash 可能在 graph commit 后被换掉。
- role-only 等不改变 value hash 的变更可走单独的 graph metadata 锁，不进入 dataflow 值锁；具体边界待定。
- hash 必须在申请锁之前可计算；因此 recipe hash 只能依赖 recipe 配置与依赖 hash，不能依赖尚未加载的值。

### 7.3 冲突矩阵

对当前事务 T 和后续事务 U：

| T.read | T.write | 说明 |
| --- | --- | --- |
| U.read ∩ T.read = 任意 hash | — | 读读并行 |
| U.write ∩ T.read | — | 若 hash 不同，U 必须等待 T；若 hash 相同，内容等价，可允许/in-flight 合并 |
| — | U.read ∩ T.write | U 必须等待 T commit（strict 规则）；可选优化：如果已有同 hash 的 committed cache/instance，可读旧值 |
| — | U.write ∩ T.write | hash 不同则串行；hash 相同为等价写，可合并/去重 |
| U.write ∩ T.write（同 URI/不同 hash） | | 串行，保证同一 URI 的 value 版本有序 |

### 7.4 锁键与生命周期

- 锁按 URI 建立，记录当前 reader/writer 集合的 hash/version；冲突判断需要 hash。
- 同一 URI 同 hash 视为同一内容版本；同 URI 不同 hash 是不同 value 版本，必须串行。
- 事务持锁范围：从 candidate 校验/执行前开始，到 commit 成功或失败/取消释放。
- 后续请求等待时不得持有 manager 大锁、cache 分片锁或其他可能阻塞 commit 的锁；等待应是可取消的异步/排队状态。
- 等待结束后必须重新校验 base graph epoch 和 candidate hash；不能直接执行等待前的旧 candidate。
- 等待者如果 candidate 失效（依赖 hash 改变），应释放 pin、重建 candidate/重新申请锁。

### 7.5 死锁与公平性

- 多节点锁必须原子获取或按规范化顺序（例如 URI 排序）获取；否则两个事务可能交叉等待。
- 不能在 strand 上同步阻塞等待锁；batch 协调器应维护等待队列，等待不阻塞整个 strand。
- 需要超时/取消/公平队列，避免长加载或异常事务永久饿死后续请求。
- 数据流依赖理论上形成 DAG；如果检测到循环等待，应视为 graph/hash 不一致或事务合并冲突，需要报错/中止。
- 锁管理器可与 graph commit 全局锁分离；锁顺序建议：**dataflow 锁 → cache 短锁/pin → manager 大锁**，永不反向。

### 7.6 `shared_ptr` 是否足够

在上述锁规则满足时，`shared_ptr<const any_value>` + cache pin 足以保证输入值的**生命周期和版本稳定**：

- 输入值不会被并发事务替换（writer 冲突等待）；
- 不会读取未提交的写节点（reader 冲突等待）；
- 同一 hash 的并发写是内容等价，可合并；
- cache pin 防止条目被淘汰；
- 已发布 asset_data 由 shared_ptr 持有，不因 manager 替换 slot 的 data_ 而销毁。

但必须补三个前提：

1. **所有数据写者参与同一协议**：包括 recipe 更新、manual instance 替换、任何直接写 cache 的入口。
2. **外部可变源必须版本化**：外部文件/网络数据变化若不在 hash 中，协议无法阻止内容变化；需要 source content hash、source lock 或不可变快照。
3. **manual asset 有 value identity**：没有 hash 就没有冲突判断；需要稳定的 content token/version。

### 7.7 与 graph 全局锁的关系

- dataflow 锁保护“值/版本”，graph 全局锁保护“图结构和 commit 原子性”。
- graph commit 应用 delta 时必须基于当前 graph 并校验 base epoch；不能拿执行前的整图快照覆盖执行期间其他不相交更新。
- recipe 更新如果改变 value hash，应拿 dataflow write 锁；如果只改 role/metadata，可只走 graph 全局锁（边界待定）。
- 不相交的 graph commit 可以与执行并行；commit 时合并 delta；dataflow 锁只阻止重叠值。
- 当前 graph 与 instances 都在 manager 大锁下；graph 全局锁可视为 manager 大锁的一部分。

---

## 8. load-gated transaction 与 gated 范围

### 8.1 已确认：范围是“当前正在加载的节点”

- 只有本次执行 subgraph 中的节点受“执行成功才 commit”的门控。
- 未执行的 recipe node，即使有旧 recipe，其加载是否成功也是未知的；新 recipe 加载失败就是普通加载失败。
- 已加载的旧 instance 继续作为 last-known-good 服务；新 recipe 未执行时，旧 instance 保留。
- 未加载的节点在新 graph commit 后没有旧 recipe fallback；这是接受的普通失败语义。
- 因此本事务不保证“整个新 graph 的所有 recipe 都可用”，只保证本次执行子图的数据物化与 graph/instances 的 all-or-none。

### 8.2 事务流水线

```text
1. 请求/batch 入队，捕获 base graph epoch。
2. 计算 candidate subgraph、节点 recipe hash、read/write set。
3. 校验 schema、DAG、依赖、role、owner 等。
4. 获取 dataflow 锁（或记录版本，见乐观模式）；等待者不阻塞 strand。
5. pin intermediate cache keys；捕获输入 any_value/instance 的 shared_ptr。
6. 构建 recipe execution graph（stdexec）：
   - 每个节点消费已固定的 any_value；
   - 中间节点产出 any_value；
   - terminal 产出 staged any_value。
7. 执行 execution graph。
8. 成功：
   - 在 manager 大锁内应用 graph delta；
   - 给 terminal any_value 包装 instance，分配 recipe_revision/generation；
   - 发布 instances，更新 manager published table/generation；
   - 释放旧 instance 引用（锁外析构）；
   - 释放 dataflow 锁与 cache pins。
9. 失败/取消：
   - 丢弃 staged graph/instances；
   - graph/instances 不变；
   - cache 中 ready 的 hash 化 any_value 可保留，供重试复用；
   - 释放 dataflow 锁与 pins。
```

### 8.3 batch all-or-none

- 一个 batch 内任一次执行失败，整个 batch 的 graph + instances 都不提交。
- 这意味着与失败 terminal 同 batch 的无关 graph 变更也不会提交；batch 策略应只聚合相关配置变更/共享依赖闭包，避免把无关资源绑死。
- 用户取消、超时、外部 IO 失败要不要让整个 batch 失败，需要单独定义；建议区分“事务失败”和“单个 terminal 可重试失败”。
- 成功 batch 中未执行的 graph 变更会一起 commit，成为“未验证但 schema 合法”的配置；后续加载失败是普通失败（§8.1）。

> **当前实现默认（本阶段）**：整个 `load_plan` 就是一个 failure domain，任一 load 节点失败则整个 plan all-or-none。后续可以细化为多个 `load_closure`/独立失败域，但共享 **produced intermediate** 节点的 closure 会在失败传播与提交归属上耦合：要么把它们合并成同一失败域，要么显式定义共享节点的失败/提交语义。该细化本轮不实现，先记录在这里，避免提前暴露部分成功 API。

### 8.4 旧 graph 与旧 instance

- 执行期间旧 graph 仍 active；新 graph 在成功 commit 前不可见。
- 旧 asset_data 由 shared_ptr/pins 持有，commit 替换 slot 的 data_ 不会销毁旧值。
- commit 后旧 hash 的 cache entry 仍可被重试/旧快照使用，按 pin/TTL 淘汰。
- 失败 transaction 不消耗 graph revision；失败 batch 的 candidate hash 仍可在 cache 中复用。

### 8.5 graph delta 与 base epoch

- 执行期间可能有不相交节点的 graph commit；本事务 commit 时必须：
  - 基于当前 graph 应用本次 delta；
  - 校验 base graph epoch 与 write/read set 的 hash 未被改变；
  - 不能整图替换旧快照，否则丢失其他更新。
- 如果 base 已变化且与本次 write set 重叠，dataflow 锁应在更早阶段阻止；如果检测到，必须中止/重建 candidate。

---

## 9. manager 大锁与 commit 细节

### 9.1 单一锁范围

已确认：recipe graph 与 instances 都由 manager 大锁解决。

- 读者（manager get、asset_set update、load 构建输入）取共享锁；
- commit 取唯一锁，应用 graph delta + instance 发布；
- 数据流锁在 manager 大锁之外/之前获取；**不要持有 manager 大锁再去等待 dataflow 锁**。

### 9.2 锁顺序建议

```text
dataflow value locks
  → cache shard locks（只做短暂操作）
  → manager big lock（唯一锁 commit / 共享锁读取）
```

- 反向路径（先 manager 大锁再等 dataflow/cache）禁止。
- 等待 dataflow 锁时不持 manager 大锁。
- cache 计算不持 manager 大锁；需要读取当前 instance 时短暂获取共享锁后释放。
- 淘汰/析构在锁外执行。

### 9.3 commit 需要预分配

为了让 commit 尽量不可失败：

- 预分配新 graph node/edge/adjacency/map 节点；
- 预构造 terminal `instance` wrapper（payload + metadata 已就绪）；
- 如果 generation 只能提交时写入，预留 stamp 步骤，不分配；
- 预分配 published table 更新所需节点；
- 所有校验/分配成功后，才进入 manager 唯一锁做 swap。

如果 commit 内 allocation 失败，必须保证 graph、instances、generation、revision 完全不变。

### 9.4 revision 与 generation

- 成功 commit 才分配 recipe_revision 给变化节点；
- 失败事务不消耗 revision；
- terminal instance 在 commit 时分配 generation；中间 any_value 永远没有 generation；
- 同一 batch 多个 terminal：在 manager 大锁内分配唯一 generation；asset_set/读者在大锁内看到整批发布；
- 旧 instance 引用移出锁外释放，避免在锁内运行昂贵析构。

### 9.5 graph delta 与 commit 可见性

- graph + instances 在同一唯一锁内切换；读者不能看到新 graph + 旧 instances（反之亦然）。
- 只应用本次事务的 candidate delta，不覆盖执行期间其他不相交 commit。
- commit 后更新 `config_epoch`/graph 版本（若引入），供后续请求判断 base。
- 如果 slot 的 `data_`/asset 表与 graph 由同一大锁保护，`asset_set::update` 和 `manager::get` 的快照语义仍然成立。

### 9.6 跨 terminal 一致性

- 大锁 + 批量 commit 可以让一批 terminal instance 同时可见。
- 如果允许逐个 terminal 发布，就可能出现部分可见；建议 batch commit 统一发布。
- manager generation 可以按 batch 或 per-publication 分配；当前 `compute_updates` 已按 `shared_ptr<asset_data>` 指针身份判断变化，generation 只作为 `asset_set`/`asset_set::snapshot` 的表级 epoch。

---

## 10. 失败、取消、重试、可观测性

### 10.1 失败分类

| 场景 | graph | instances | cache | 处理 |
| --- | --- | --- | --- | --- |
| schema/DAG/依赖校验失败 | 不变 | 不变 | 不写 | 返回校验错误 |
| 执行失败（loader/IO/producer） | 不变 | 不变 | 已成功产的 any_value 可保留 | 失败 handle/错误；可重试 |
| 取消/超时 | 不变 | 不变 | 保留已 ready 条目，释放 pins | 取消状态；按策略重试 |
| 等待 dataflow 锁超时 | 不变 | 不变 | 释放 pins | 重新排队/报错 |
| commit 分配失败 | 不变 | 不变 | 保留 | 预分配到位以避免；否则中止 |
| commit 成功 | 应用 delta | 批量发布 | pins 释放，entry 可继续缓存 | — |

### 10.2 旧 instance 永远优先

- 新 recipe 加载失败不得清空或替换 `asset_slot::data_`。
- 已加载旧 instance 继续服务，直到新版本成功发布或 demand 归零被回收。
- 旧 `asset_set::snapshot`/shared_ptr 永远保持旧值。

### 10.3 自动回退

- 配置校验失败：candidate 不提交，旧 graph 自动继续（无需回滚）。
- 执行/加载失败：**不回滚 graph**；旧 instance 保留；新 recipe 作为配置仍可保持/重试。
- 不做“因为某 terminal 加载失败就自动回退整张 graph”；提供显式回滚/重新 apply 旧 snapshot 的工具。
- 如果业务要求 commit 前预检可用性，在 batch 内对 critical/已请求 terminal 做 preflight；但这不能保证未来加载永远成功。

### 10.4 可观测性

建议按 URI/transaction 记录：

- recipe id/uri、recipe hash、recipe revision、config epoch；
- transaction id、batch、read/write set 大小、锁等待时间；
- cache hit/miss/in-flight、pin 数、淘汰原因；
- 执行阶段、失败 loader/节点、错误码；
- commit 的 revision/generation delta；
- 是否使用了 speculative/old hash 数据；
- 重试次数、退避、最终状态。

---

## 11. 不变量

1. 同一 `(cache_domain, uri)` 至多对应一个逻辑 value；recipe hash 不做，缓存失效策略另定。
3. intermediate `any_value` 没有 generation；只有 terminal 在 commit 后拥有 instance generation。
4. graph/instances 的可见切换在 manager 大锁内完成；读者只能看到旧或新，不会看到混合。
5. 执行事务的 read set 中每个 `(uri, hash)` 在事务期间保持稳定；write set 中的值在 commit 前不被其他事务读取（除非同 hash 的已提交值）。
6. 失败事务不改变 graph topology、revisions、published instances、generation。
7. 失败事务的 hash 化中间产物可以保留；pin=0 后由 TTL/字节压力回收。
8. 同一 URI 的不同 hash 值不能并发写；同一 hash 的并发写视为可合并的等价计算。
9. `any_value`/instance/asset 的引用计数保证：cache 淘汰、graph commit、asset latest_ 替换不会让正在使用的数据悬空。
10. commit 的 generation/revision 只前进，不回滚；失败事务不消耗它们。
11. terminal instance 的 generation 唯一且单调；intermediate 无 generation。
12. 数据流锁/manager 大锁的获取顺序固定，等待锁时不持有会阻塞 commit 的锁。
13. 外部可变输入必须被 hash/版本/lock 覆盖，否则缓存和 dataflow 稳定性不成立。
14. cache 的 key 不包含 revision；revision 变化但内容 hash 相同的值可以复用 cache（是否允许由 producer 确定性保证）。
15. 角色/terminal 性与 value hash 解耦；role 变化不走 value cache key。

---

## 12. 当前实现缺口

当前代码（截至本文）只有数据模型骨架：

- 私有 `manager::state` + `detail::asset_slot_set` 已实现：graph/slots 同一把 state mutex，slot 查找/创建/计数/generation 由 slot set 承接，manager 方法转发；manager 公开方法改名为 `asset_contains`/`asset_generation`/`asset_use_count`。manager 另持有已实现的 `detail::producer_registry`。
- detail `recipe_graph` 有带 name 的 DAG 依赖边、edge_count、节点查询、环/重复 name/重复边拒绝、`for_each_node` 和可选 `recipe_definition` payload；没有 revision/hash、source、role 的图级校验、节点删除实现、candidate snapshot。`build_sub_graph`（返回 owned graph）与 `merge_sub_graph` 已实现；`erase_node` 只有声明。
- 已有最小 `desc::recipe` DTO（公开）与不可变 `detail::recipe_definition`（detail；持有非拥有 producer_base* 和 producer_desc）；`manager::spawn_upsert_recipe` 已实现 `desc::recipe` → definition、URI/kind/producer 预校验、source params 绑定并提交 request；coordinator 实现最终图依赖/环校验、claims admission、波前 producer 执行、取消/进度与成功 graph commit；`load_claims::conflicts_with` 用于 admission；已有 `detail::load_plan`：完整 sub graph 快照、pinned asset_data 输入、dirty/load 集合、dependency-first order、所有子图节点 definition 校验。已实现 graph → load_plan builder（update `build_load_plan` 与 acquire `build_acquire_plan`，共享 finalize pipeline）、`detail::load_executor` 波前执行、claim admission 与 commit-time publication/generation；`recipe_source_update`/stage/完整候选子图、source/priority/hash、节点删除仍未实现；`recipe_json` adapter 与 typed decoder 已实现。
- `load_coordinator` 已接入 manager，实现队列/update+acquire plan 派生/claims admission/波前执行/取消/进度/成功提交（update merge graph，acquire 只发布）；plan/claims 派生与 producer 执行由 `detail::load_executor` 承担；`producer_base` 已公开、`producer_registry` 已实现（id→unique_ptr）；reload 请求仍返回 `operation_not_supported`；load plan 整体仍是单 failure domain，多 `load_closure`/独立失败域与共享 produced intermediate 节点的语义尚未实现（见 §8.3）。
- `manager` 有 acquire/get/compute_updates/asset_contains/asset_generation/asset_use_count 与 `spawn_upsert_recipe`；recipe upsert 已走 coordinator 的波前执行与发布；acquire 已接入按需加载（typed handle、未知 recipe/取消/失败经 expected value 报告）；没有 cache、dataflow 锁。
- `asset_set` 有 map/pin/update，但只服务已发布 asset_data；没有 intermediate 概念。
- `asset_data` 有 kind/create_by/legacy int 元数据/impl，但没有 generation、也没有 `any_value` 层；generation 只作为 manager 的表级 epoch。
- resource 的 detail producer 现在直接引用 stdexec::task；仍不引用 scope_handle，也不依赖 Boost。
- URI 侧有 benchmark/tests，但 recipe/cache 没有基准。

需要新增或重构的主要组件：

1. desc::recipe/source_update/serialization/stage/recipe_subgraph/candidate graph；recipe payload/source/role/hash。
2. `any_value` 与 `instance` 包装关系。
3. global intermediate cache（sharded LRU/byte/TTL/pin/in-flight）。
4. dataflow lock manager（read/write set、hash conflicts、wait queue）。
5. execution graph 构建与执行（stdexec 集成/线程模型）。
6. manager 大锁内 graph delta + instances batch commit，generation/revision 分配。
7. batch scheduler / transaction coordinator（合批策略暂不定）。
8. 错误/诊断/指标。
9. 测试与基准。

---

## 13. 建议的实现顺序

1. **身份层**：定义 recipe hash canonicalization、`any_value`、value identity（含 manual asset）、`instance` 包装接口；先用纯数据测试验证。
2. **cache 核心**：entry、pin、shard、LRU、byte budget、TTL、in-flight、speculative；先用假 any_value 测试。
3. **recipe 创建与 graph 演进**：desc::recipe/JSON adapter、stage、source/role/hash、candidate snapshot、node deletion、图 delta 校验。
4. **dataflow lock manager**：read/write set、冲突矩阵、原子/有序获取、等待/超时/cancel。
5. **execution graph**：节点求值接口、输入 any_value 捕获、terminal any_value 产出；确定 stdexec 依赖策略。
6. **事务 commit**：manager 大锁、预分配 wrapper、graph delta、batch instance publish、generation/revision。
7. **失败/取消/重试**：pin 清理、speculative cache、错误上报、锁释放。
8. **合批/critical preflight**：先做简单按请求独立事务，再考虑合批和 activation gate。
9. **benchmark/metrics**：cache 命中、锁等待、submit/commit 延迟、内存峰值。

---

## 14. 待定问题

1. recipe hash 的精确序列化、hash 算法/长度、是否做 full fingerprint 校验。desc::recipe/stage 的待定项见 §3.8。
2. 外部可变源/loader 版本的契约，以及 manual asset 的 value identity。
3. `any_value` 的公开程度与 API（公开 vs detail；loader/producer 如何返回）。
4. cache 的 weight 来源（producer 提供/kind estimator/默认）。
5. pin 的排队超时、配额、是否随请求取消。
6. 同 hash 并发写的合并策略（in-flight 共享 vs 简单串行）。
7. dataflow 锁管理器的实现（中心锁表/每 URI 条件变量/乐观版本+commit 校验）。
8. 等待锁期间 candidate 重建策略；是否需要“等待后重新计算 hash”。
9. batch 合批策略与 all-or-none 边界；用户取消/独立失败是否可隔离。
10. 是否引入 activation gate/preflight；是否允许 per-URI 旧 recipe fallback（本设计目前按 gated 范围接受普通失败）。
11. commit 内 instance wrapper 的预分配/stamp 机制，以及 instance 不可变性的精确边界。
12. graph delta 与并发不相交 commit 的合并/epoch 校验细节。
13. terminal generation 的 batch 语义（每 instance 唯一 vs 每 batch 一个 generation）。
14. cache 淘汰的析构线程/预算线程；资源库当前不创建线程，由谁驱动 TTL 维护。
15. 是否/何时需要 persistent cache（跨进程），以及环境指纹。
16. `stdexec` execution graph 与 resource 当前依赖方向的整合方式。

---

## 15. 结论

- **intermediate 用内容 hash 缓存**：未 commit 也可写，失败重试可复用；pin=0 后 TTL + 字节 LRU 回收。
- **any_value / instance 分层**：commit 前都是无 generation 的 any_value；terminal 在 commit 时才包装 instance 并获得 generation/revision。
- **dataflow 锁**按 `(uri, hash)` 固定 subgraph 的输入/输出值；不同 hash 的写与读串行，同 hash 等价计算可合并。
- **manager 大锁**同时保护 graph 与 instances，commit 原子切换；失败不改旧 graph/instances。
- **gated 范围**只覆盖当前正在加载的节点；未执行节点的 recipe 变更 commit 后按普通加载失败处理。
- 关键前提：recipe hash 必须完备且确定，所有写者参与 dataflow 协议，commit 预分配且不可失败。

本文是后续实现的总纲；细节实现和 API 形状需要在具体阶段结合测试再固定。
