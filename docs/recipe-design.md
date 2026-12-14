# Recipe 描述与图设计

> 模块：Recipe 描述与图（`desc::recipe`、producer params、格式解码/导入、`detail::recipe_definition`、`detail::recipe_node`/`recipe_graph`）
>
> 实现现状见 [recipe-module.md](recipe-module.md)；剩余工作见 [recipe-todo.md](recipe-todo.md)；总体设计见 [overall-design.md](overall-design.md)。

## 1. 目标与范围

Recipe 模块把“一个资源应该如何被构建”从**外部描述**逐步收敛成**可执行、可校验的内部定义**：

```
wire 文档（JSON/未来 YAML/XML）
  │ 格式 adapter：只做结构解析
  ▼
desc::recipe（公开描述；纯值、无校验）
  │ manager::make_recipe_definition：语义校验 + producer 解析 + 参数解码
  ▼
detail::recipe_definition（不可变内部内容；已规范化）
  │ detail::recipe_graph / load_plan：拓扑与执行快照
  ▼
load 模块（见 load-design.md）
```

设计边界：

- 本模块**不做**加载调度、producer 执行或提交；这些属于 load 模块。
- 本模块**不做** stage/候选子图 API；这些是后续设计（见 [recipe-todo.md](recipe-todo.md)）。
- 图表达拓扑、定义和 graph-local revision；revision 不是内容身份，不持久化，也不能跨 graph 比较。

## 2. 公开描述 `desc::recipe`

`desc::recipe` 是唯一公开的 recipe 描述类型，位于 `cyberverse::resource::desc`，是纯 aggregate、无校验：

| 字段 | 类型 | 语义 |
| --- | --- | --- |
| `uri` | `std::string` | 目标资源的精确 URI 文本 |
| `role` | `desc::recipe_role` | `intermediate`（只作为依赖求值）/`terminal`（公开可请求根） |
| `dependencies` | `std::optional<std::unordered_map<std::string, desc::recipe_dependency>>` | 可选；key 是 producer 输入端口名，值只存依赖 URI 文本 |
| `producer` | `desc::producer` | `id`（必填）、`version`（wire 必填）、可选 `params` |

设计要点：

- 输出 kind 不存放在 `desc::recipe` 中；转换 definition 时由 `uri` 派生。这样“同一文本不同 kind”在描述层就不可能表达。
- 依赖名是 producer 输入端口，依赖 URI 是图身份；一个 dependent 在本阶段不能对同一 dependency 节点使用两个不同名字。
- `desc::producer_params` 有三态：`empty`、`decoded`、`source`。
  - `decoded` 是 producer 拥有的不可变 `shared_ptr<const void>` 值（程序化构造）；
  - `source` 是 wire adapter 通过 `from_source(format, text)` 原样保存的自包含文本 + 格式标签；空文本归约为 empty；
  - source 的 format/text 私有，只公开 `state()`；typed 解码统一走 `desc::params_decoder<T>`。
- source 只是**暂存态**：必须在 `manager::make_recipe_definition()` 中经 producer registry 的 `bind_params()` 由 producer 的 `load_params()` 解码，才能构造 `recipe_definition`；definition 构造函数拒绝 source。

设计理由：

- 描述层与执行层分离：importer 不需要 producer registry，producer 也不需要理解 JSON/YAML 类型。
- 用 `kind` 标签 + 非拥有 producer 指针保存“已解析的执行契约”，避免在每次执行时重新解析 URI/查找 producer。
- params 三态让“程序构造”和“文本导入”共享同一目标类型，同时把格式解析限制在可选 target 内。

## 3. 格式与解码

### 3.1 格式枚举与错误域

- `desc::recipe_format`：`json`、保留 `yaml`/`xml`；append-only。
- `desc::format_errc`：`unsupported_format`、`invalid_state`、`syntax_error`、`type_mismatch`、`unknown_field`、`out_of_range`、`element_count_mismatch`。
- `desc::recipe_errc`：`io_error`、`syntax_error`、`schema_mismatch`、`too_large`；配套 `recipe_diagnostic{code, source, path, message}` 与 `recipe_import_result = expected<vector<recipe>, vector<recipe_diagnostic>>`。
- 三个错误域互相独立：`errc`（URI 身份）、`format_errc`（参数解码）、`recipe_errc`（整份配置导入）。recipe 语义错误不属于其中任何一个，由 manager 转换返回 `std::error_code`（`std::errc`）。

### 3.2 解码器

`desc::params_decoder<T>`（可选头 `desc/format_decoder.hpp`）：

- `params_decoder_base<T, Derived>::decode(params, value)` 负责格式分派：检查 source 状态，按私有 format 构造 reader，再调用 `Derived::decode_value(reader, value)`；未编译的格式返回 `unsupported_format`。
- primary template 用 Boost.Describe 遍历 public 成员：先拒绝未知字段，再递归解码已知成员；缺失字段保留 `T{}` 默认值。
- 库内特化覆盖 bool、有符号/无符号整数、float/double、string、vector、map<string,T>、optional、described enum；整数用 `std::in_range` 检查范围，浮点拒绝非有限/溢出，枚举只接受字符串名。
- producer 可以全特化 `params_decoder<T>`，只实现 `decode_value`，用于私有类型/自定义语义。
- reader 是模板化的 const 值类型接口（valid/error/is_null/member/for_each_member/for_each_element/as_bool/as_int64/as_uint64/as_double/as_string）；JSON reader 解析一次并共享根 `boost::json::value`。
- 解码器测试以内存 reader 为主；启用 JSON 时额外覆盖 `json_reader` 的真实解析路径，关闭 JSON 时覆盖 `unsupported_format`。泛型遍历需要 Boost.Describe。

### 3.3 JSON 导入

`desc::parse_recipe_json(string/istream/file)`：

- schema：`{"schema": 1, "recipes": [...]}`；recipe 的 `uri`/`role`/`producer`、producer 的 `id`/`version`、dependency 的 `uri` 必填；`dependencies` 与 producer `params` 可缺省为 `nullopt`。
- 复用 Boost.JSON 的 described-class/enum 转换；`producer_params` 用自定义 `tag_invoke` 保存原始 JSON 片段（`from_source(json, serialize(value))`）。
- 限制：16 MiB、4096 recipes、JSON 深度 64。
- 未知字段忽略；Boost.JSON DOM 把重复 key 折叠为最后一个值；重复 key 拒绝尚未实现（TODO）。
- **只做结构解码**：URI 有效性、空依赖名、重复/自依赖 URI、重复 recipe URI、producer 查找、参数解码都在 manager 的定义转换中处理。
- 编码：empty params → `{}`；source JSON → 原树；decoded params 无 wire 表示，编码抛 `invalid_argument`。

为什么把语义校验放到 manager：

- 同一份 `desc::recipe` 可以来自 JSON、程序构造或未来 YAML；语义规则只应实现一次。
- importer 不应该依赖 producer registry（producer 由 manager 注入）。
- 结构错误（缺字段/类型错）与语义错误（未知 producer/环/重复）需要不同的诊断和错误码。

## 4. `detail::recipe_definition`

不可变内部内容，由 `manager::make_recipe_definition` 构造：

| 字段 | 语义 |
| --- | --- |
| `uri` | 已解析的目标 URI |
| `kind` | 显式输出 kind；必须等于 `uri.kind()` |
| `role` | 可见性角色 |
| `dependencies` | `{name, uri}` 列表；按 exact URI 文本排序、无重复 |
| `producer` | 非拥有 `producer_base*`；必须非空 |
| `producer_desc` | `desc::producer`（id/version/params）；params 必须已解码 |

构造校验：

- `producer != nullptr`；params 不得处于 source 状态；kind 有效且匹配目标 URI。
- 依赖名非空且唯一；依赖 URI 唯一；依赖 URI 不得等于目标（manager 转换时拒绝；构造函数还有 debug assert）。
- 重复项抛 `std::invalid_argument`，不静默去重。
- 无 source/priority/fingerprint；definition 可拷贝，params 共享。revision 属于 graph 的 node，不属于 definition。

producer 生命周期：`producer_base*` 非拥有；registry（manager 成员，先于 state 声明）必须比 definition、graph、load plan 活得久。

## 5. Recipe 图

### 5.1 node

`detail::recipe_node` 由 graph 独占拥有：

- 持有 URI、可空 `shared_ptr<const recipe_definition>`、`dependencies()`（name→node*）、`dependents()`（反向 node set）、graph-local `revision()`。
- 不可复制/移动；地址在 graph 生命周期内稳定。
- 邻接视图只读、迭代顺序未指定；下一次边增删或 graph 销毁后失效。
- `definition()` 返回 shared_ptr；topology-only 节点为 null；load plan 要求闭包内每个节点都有 definition。
- `revision()` 表示该节点最近一次被所属 graph 写入的 revision；跨 graph 比较无意义。

### 5.2 graph

`detail::recipe_graph` 维护 URI-keyed node 与对称命名邻接：

- 边方向：`dependent -[name]-> dependency`；name 是 producer 输入端口。
- `add_node(uri)` / `add_node(uri, definition)`：同 URI 返回已有节点；带 definition 的版本只替换 payload，不动邻接。创建或替换的节点标记当前 graph revision，不推进 graph revision。
- `add_dependency(dependent, name, dependency)`：要求两个节点都存在、name 非空且在该 dependent 内唯一、同一 dependent 到同一 dependency 只允许一条边、禁止自依赖、禁止成环；成功时同步正反邻接并 `edge_count++`。
- `remove_dependency(dependent, name)` 与按 URI 的便利重载：缺失/不存在返回 false；成功时同步两侧并 `edge_count--`。
- `size()`/`edge_count()`/`for_each_node()`/`revision()`/`advance_revision()`；无内部同步、无节点删除实现。
- `build_sub_graph(span<roots>)`：返回依赖闭包的新 owned graph；缺失 root 忽略；结果中每个节点的依赖都在结果内；新 graph 从 `initial_revision` 开始，不复制 source revision。
- `merge_sub_graph(other)`：同名节点覆盖定义、保留目标已有 dependents、丢弃旧节点出边、安装入边；缺失依赖节点自动创建；先整体预检（包括环），拒绝时不改动；自合并 no-op；预检通过后的 apply 只给 basic guarantee。merge 把所有 source 节点和本次新建节点标记为目标 graph 的 `revision() + 1`，忽略 source revision；graph revision 本身由 commit 在 merge 成功后调用 `advance_revision()` 推进。
- `erase_node`：只有声明，未定义（级联删除留给后续）。

### 5.3 为什么一个 graph 类型

committed graph 与候选快照共用 `recipe_graph`：候选快照就是 `unique_ptr<const recipe_graph>`。这样：

- 图算法（闭包、合并、环检查）只有一份实现；
- node/edge 地址稳定、definition 共享，不需要 subgraph 特化类型；
- commit 直接 `merge_sub_graph(plan.sub_graph())`，候选图与已提交图同构。

代价：单类型同时承担“已提交状态”和“候选快照”两种角色，必须靠 const/所有权和调用点约束区分；候选图自己的 node revision 只在该候选 graph 内有效，merge 时会由目标 graph 重新打戳。

### 5.4 Recipe revision

- `revision_type` 是 `uint64_t`，`initial_revision == 0`；定义在 `version.hpp`。
- `recipe_graph` 持有 graph-local `revision_`；`recipe_node` 持有自己的 `revision_`。
- 赋值规则：
  - `add_node` 创建/替换节点时标记为当前 `graph.revision()`；不推进 graph revision。
  - `merge_sub_graph` 把所有 source 节点和本次新建节点标记为 `graph.revision() + 1`；target-only 节点保持旧值；source revision 被忽略。
  - update commit 在 merge 成功后调用 `advance_revision()`，graph revision 变为本次打戳值；acquire commit 不推进。
  - 因此 update commit 后，本次 merge 写入的节点满足 `node.revision() == graph.revision()`；未参与节点更小。
- revision 是“最近一次 graph 写入”标记，不是内容 diff、不是内容身份、不持久化。
- revision 与 generation 独立：revision 版本化 recipe graph，generation 版本化已发布资产表。
- 跨 graph 比较 node revision 无意义；`build_sub_graph` 和 load plan 子图是新 graph，从 `initial_revision` 开始，不继承 source revision。
- merge 预检失败不改变 revision；apply 失败沿用 basic guarantee，可能留下部分节点写入；publish 失败时 revision 已推进而 generation 未推进，见 transaction TODO。

## 6. 校验边界

| 阶段 | 负责 | 不负责 |
| --- | --- | --- |
| importer（JSON） | JSON 语法、schema==1、required 成员存在/类型、文档大小/深度/数量 | URI 语义、依赖名/重复/自依赖、producer 查找、参数解码 |
| `manager::make_recipe_definition` | URI 解析、producer id 非空/查找、依赖名/URI 唯一、自依赖、params 绑定/解码、definition 构造、producer `validate()` | 依赖是否存在于图、环、覆盖已有 recipe |
| `load_coordinator::pump` + `build_load_plan` | 重复 target、缺失依赖、整图环、dirty 传播、plan 完整性 | producer 内部语义（由 producer validate/execute 负责） |
| `load_plan` 构造 | 子图/definition/邻接/order/materialized input 一致性 | 图之外的业务规则 |

这个划分保证“同一规则只实现一次”，并让 importer 可以独立于 producer registry 编译/测试。

## 7. 并发与生命周期

- `desc::recipe`/`producer_params`/`recipe_definition` 都是值类型；构造后只读，可并发 const 访问（shared_ptr 控制块线程安全）。
- `recipe_graph`/`recipe_node` 无内部同步；由 manager state 锁串行，或由候选图构建者单线程使用。revision 的读写也遵循同一串行规则。
- definition 的 producer 指针非拥有；registry 必须先于 definition 构造、后于 definition 析构。
- graph 不可复制/移动；候选图通过 `build_sub_graph`/新建 graph 返回所有权。
- JSON importer 无可变全局状态；每次调用独立解析。

## 8. 不变量

1. `desc::recipe` 是纯值 aggregate，不携带 kind；kind 在 definition 中由 URI 派生。
2. producer params 只能处于 empty/decoded/source 之一；definition 中不得出现 source。
3. definition 依赖按 exact URI 文本排序、无重复；name 非空唯一；producer 非空。
4. graph 是 DAG；正反邻接对称；`edge_count()` 等于所有 `dependencies().size()` 之和。
5. node 地址在 graph 生命周期内稳定；graph 不可复制/移动。
6. `build_sub_graph` 的结果是依赖闭合的；`merge_sub_graph` 拒绝时会整体回退到调用前状态。
7. 所有图修改只通过 graph API；node 的邻接视图只读。
8. importer 不解析 URI/producer；manager 转换是唯一语义入口。
9. node revision 是 graph-local 的；跨 graph 比较无意义；`build_sub_graph`/load plan 子图从 `initial_revision` 开始，不复制 source revision。
10. `merge_sub_graph` 把所有 source 节点和本次新建节点标记为 `graph.revision() + 1`，target-only 节点保持旧值；merge 本身不推进 graph revision。
11. update commit 在 merge 成功后调用 `advance_revision()`，因此 merge 写入节点满足 `node.revision() == graph.revision()`；acquire commit 不改变 graph revision。revision 单调递增，且不是内容身份。

## 9. 明确不在本模块

- producer 执行、加载计划、提交：见 [load-design.md](load-design.md)。
- manager 门面/锁编排：见 [manager-design.md](manager-design.md)。
- recipe stage/source update：见 [recipe-todo.md](recipe-todo.md)。
