# Recipe 描述与图实现现状

> 模块：Recipe 描述与图（`desc::recipe`、producer params、格式解码/导入、`detail::recipe_definition`、`detail::recipe_node`/`recipe_graph`）
>
> 设计见 [recipe-design.md](recipe-design.md)；剩余工作见 [recipe-todo.md](recipe-todo.md)。
>
> 状态：描述模型、三态 params、Boost.Describe 解码、JSON importer、`recipe_definition`、图节点/边/闭包/合并、graph-local revision 均已实现；stage/source update 和节点删除未实现。

## 1. 文件与 target

| 文件 | 职责 | target |
| --- | --- | --- |
| `src/cyberverse/resource/desc/recipe.hpp/.cpp` | `recipe_role`、`recipe_dependency`、`producer_params`、`producer`、`recipe`、`from_source` | 核心 |
| `src/cyberverse/resource/desc/format.hpp` | `recipe_format` | 核心 |
| `src/cyberverse/resource/desc/format_error.hpp/.cpp` | `format_errc` / category | 核心 |
| `src/cyberverse/resource/desc/format_decoder.hpp` | `params_decoder<T>` / `params_decoder_base<T,Derived>` / 内置特化 | `format_decoder`（Boost.Describe） |
| `src/cyberverse/resource/desc/format/recipe_import.hpp/.cpp` | `recipe_errc`、`recipe_diagnostic`、`recipe_import_result` | `format_import` |
| `src/cyberverse/resource/desc/format/json/json_reader.hpp` | JSON reader（decoder 使用） | `format_json`（Boost.JSON） |
| `src/cyberverse/resource/desc/format/json/described_recipe.hpp` | recipe/producer/dependency/role 的 Boost.Describe 元数据 + 根文档类型 | `recipe_json` |
| `src/cyberverse/resource/desc/format/json/described_json.hpp` | `producer_params` 的 `tag_invoke` 编解码 | `recipe_json` |
| `src/cyberverse/resource/desc/format/json/recipe_json.hpp/.cpp` | `parse_recipe_json(string/istream/file)` | `recipe_json` |
| `src/cyberverse/resource/detail/recipe_definition.hpp/.cpp` | 不可变 definition、依赖规范化 | 核心 |
| `src/cyberverse/resource/detail/recipe_node.hpp` | 图节点、邻接视图、definition payload | 核心 |
| `src/cyberverse/resource/detail/recipe_graph.hpp/.cpp` | 节点/边、闭包、合并 | 核心 |

构建边界：核心 target 不链接 Boost；`CYBERVERSE_RESOURCE_WITH_FORMAT_DECODER`（默认 ON）提供 header-only decoder；`CYBERVERSE_RESOURCE_WITH_JSON`（默认 ON）提供 JSON reader/importer。include `desc/format_decoder.hpp` 的 producer 必须链接 `format_decoder` 和所有已启用格式 target。

## 2. `desc::recipe` / params 实现

- `recipe_role`：`intermediate = 0`、`terminal`；`to_string` 返回 `"intermediate"`/`"terminal"`。
- `recipe_dependency`：只有 `std::string uri`；name 是 `dependencies` 的 key。
- `producer_params`：
  - `value_state{empty, decoded, source}`；默认构造 empty。
  - `producer_params(shared_ptr<const void>)`：null → empty，否则 decoded。
  - `template <class T> producer_params(T)`：`make_shared<T>` 存 decoded；排除自身类型。
  - `from_source(format, text)`：空文本返回 empty；否则存 `shared_ptr<const string>` + format，state=source。
  - `empty()`、`state()`、`get()`、`as<T>()`；source 的 format/text 私有，`params_decoder_base` 与 `producer_params_access` 是 friend。
  - copy 默认（共享 decoded/文本）；move 把源置 empty。
- `producer`：`id`、`version`（默认 0）、`optional<producer_params> params`。
- `recipe`：`uri`、`role`、`optional<map<string, recipe_dependency>> dependencies`、`producer`；没有 kind 字段，aggregate 无校验。

## 3. 解码器实现

`params_decoder_base<T, Derived>::decode`：

1. 要求 `params.state() == source` 且 `text_` 非 null，否则 `invalid_state`；
2. `switch(format_)`：JSON 编译时构造 `json_reader`，`!valid()` 返回 reader.error()，否则调用 `decode_value`；
3. 其它/未编译格式返回 `unsupported_format`。

`params_decoder<T>` primary template：

- `static_assert` 要求 `describe_members<T, mod_public>` 非空；
- 先 `reader.for_each_member` 检查每个 key 是否在 `has_described_member<T>` 中，未知字段返回 `unknown_field`（在修改输出前）；
- `mp_for_each` 遍历 described members：`reader.member(name)` 缺失则跳过（保留 `T{}` 默认值），存在则递归 `params_decoder<MemberType>`；
- 第一个错误停止。

内置特化：

| 类型 | 行为 |
| --- | --- |
| `bool` | `as_bool` |
| `std::string` | `as_string` → assign |
| 有/无符号整数（非 bool） | `as_int64`/`as_uint64` + `std::in_range`；越界 `out_of_range` |
| `float`/`double` | `as_double`；拒绝非有限；float 额外检查 `max()`；越界 `out_of_range` |
| described enum | `as_string` 精确匹配 enumerator 名；未知 `type_mismatch`；不接受整数 |
| `std::vector<T>` | clear 后逐元素 decode + push_back |
| `std::map<std::string,T>` | clear 后逐 member decode；重复 key `type_mismatch`（reader 已折叠 JSON 重复 key） |
| `std::optional<T>` | null → reset；否则 decode T |
| 自定义 | producer 可全特化 `params_decoder<T>` 只实现 `decode_value` |

JSON reader：

- 构造时 `boost::json::parse`，失败置 `error_ = syntax_error`、`node_ = nullptr`；
- 子 reader 共享根 `shared_ptr<const value>`，因此 `member()/for_each_*()` 返回的 reader 在根存活期间有效；
- `as_int64` 接受 uint64（在 int64 范围内），`as_uint64` 接受非负 int64，`as_double` 接受整数；越界返回 `out_of_range`；类型不符返回 `type_mismatch`；空/语法错误返回 `syntax_error`。

## 4. JSON importer 实现

- 常量：`kMaxConfigBytes = 16 MiB`、`kMaxRecipes = 4096`、`kMaxJsonDepth = 64`。
- `parse_document`：`boost::json::parse`（`max_depth`）→ `value_to<json_recipe_document>` → `schema == 1` 检查 → `recipes.size() <= 4096`。
- 错误映射：
  - parse error → `recipe_errc::syntax_error` + message；
  - `bad_alloc` 重新抛出；
  - 其它 `std::exception`（缺字段/类型错）→ `schema_mismatch`；
  - schema 非 1 → `schema_mismatch`；
  - 超过 recipe 数 → `too_large`；
  - string/stream 超过 16 MiB → `too_large`；stream bad → `io_error`；文件打不开 → `io_error`。
- `recipe_diagnostic` 携带 `{code, source, path(空), message}`；返回 `recipe_import_result`，成功拥有 descriptions，失败拥有 diagnostics，不混合。
- described 元数据在 `described_recipe.hpp`：`BOOST_DESCRIBE_STRUCT(recipe_dependency, (), (uri))`、`producer(id, version, params)`、`recipe(uri, role, dependencies, producer)`、`BOOST_DESCRIBE_ENUM(recipe_role, intermediate, terminal)`；根文档 `json_recipe_document{schema, recipes}`。
- `producer_params` 的 `tag_invoke(value_to)` 保存原始片段：`from_source(json, boost::json::serialize(json))`；`value_from` 对 empty 输出 `{}`，对 source JSON 重新 parse 后输出，对非 JSON source/decoded 抛 `invalid_argument`。
- 未知字段：Boost.JSON described-class 默认忽略；重复 JSON key：DOM 默认 last-wins（未拒绝）。

## 5. `recipe_definition` 实现

构造顺序：

1. 保存 target/kind/role/dependencies/producer/producer_desc；
2. `assert(target_.is_valid())`；
3. producer null → `invalid_argument`；
4. params 为 source → `invalid_argument`；
5. kind 无效或 `kind != target.kind()` → `invalid_argument`；
6. 依赖遍历：`assert(uri.is_valid())`、`assert(uri != target)`；name 空/重复、URI 重复 → `invalid_argument`；
7. 按 `uri.text()` 升序 `std::sort`。

访问器：`uri()`、`kind()`、`role()`、`dependencies()`（span）、`producer()`、`producer_desc()`。

## 6. 图实现

`recipe_node`：

- 私有构造（带/不带 definition），`friend recipe_graph`；
- `definition_` 是 `shared_ptr<const recipe_definition>`；graph 可替换 payload；
- `dependencies_` 是 `unordered_map<string, recipe_node*, name_hash, name_equal>`（transparent lookup）；
- `dependents_` 是 `unordered_set<recipe_node*>`；
- `revision_` 是 graph-local revision，初始 `initial_revision`；`revision()` 只读；
- 节点不可复制/移动。

`recipe_graph`：

- 持有 `revision_ = initial_revision`；`revision()` 只读，`advance_revision()` 在成功 merge 后 +1。
- `add_node(uri)`：不存在则 `new recipe_node{uri}` + `try_emplace`，新节点标记当前 graph revision；已存在直接返回。
- `add_node(uri, definition)`：断言 definition 非空、URI/kind 匹配；不存在则创建带 definition，存在则只替换 `definition_`；创建/替换的节点标记当前 graph revision。
- `add_dependency`：空 name、缺失节点、自依赖、name 已存在、已有到同一节点的边、`creates_cycle` 均返回 false；先插入正邻接，再插入反邻接；反邻接插入抛异常/失败时回滚正邻接并（异常时）重新抛出；成功 `edge_count_++`。
- `creates_cycle`：从 dependency 沿 `dependencies_` DFS，若能到达 dependent 则有环。
- `remove_dependency(name)`：查正邻接；erase 正邻接、erase 反邻接、`edge_count_--`。
- `remove_dependency(uri)`：在正邻接中找指向该节点的唯一边；语义同上。
- `build_sub_graph(roots)`：从存在的 roots 沿 `dependencies()` DFS 收集闭包；先加节点（有 definition 则带 payload），再加边；边被拒绝时抛 `std::logic_error`（闭包内部不应发生）；返回 `unique_ptr<recipe_graph>`。新 graph 从 `initial_revision` 开始，节点 revision 为 `initial_revision`，不复制 source revision。
- `merge_sub_graph(other)`：
  1. 自合并返回 true；
  2. 收集 source nodes，校验每个带 definition 的 source 节点 URI/kind 与节点一致，不一致返回 false；
  3. 构建完整 post-merge 邻接：目标已有节点若 source 带 definition 则用 source 的出边替换，否则保留原出边；source 新节点加入；缺失依赖补 topology-only 节点；
  4. 对完整图做 Kahn 环检查，失败返回 false（未改动）；
  5. apply：对带 definition 的 source 节点删除旧出边；`add_node` 安装 definition（或补 topology-only 节点）；按 source 边逐条 `add_dependency`；
  6. 预检通过后 apply 阶段若边仍被拒绝抛 `std::logic_error`；`bad_alloc` 只给 basic guarantee；
  7. revision：所有 source 节点和本次新建节点标记为 `graph.revision() + 1`；target-only 节点保持不变；source revision 被忽略；graph revision 不在此处推进。
- `erase_node(uri)` / `erase_node(span)`：只有声明（`TODO(recipe-graph)`），没有定义；测试只用 `decltype` 固定签名，不 odr-use。

## 7. 测试覆盖

- `test/resource_model_test.cpp`
  - `desc::recipe carries producer and named dependencies`：字段/默认值/依赖 map/producer。
  - `producer params carry decoded values or source fragments`：empty/decoded/source、`from_source("")`、`as<T>`、copy/move。
  - `recipe_definition normalizes named dependencies`：排序、name/URI 去重、kind、source params 拒绝。
  - `recipe_node carries an immutable definition`：payload 挂载/替换、邻接不变。
  - `recipe_graph manages named dependencies`：节点去重、命名边、正反邻接、按 name/URI 删除、`edge_count`。
  - `recipe_graph rejects cycles and keeps named adjacency symmetric`：直接/间接环、自依赖、重复 name/边。
  - `recipe_graph builds dependency closures and merges candidates`：闭包、覆盖、自合并 no-op。
  - `recipe_graph assigns graph-local revisions on merge`：节点初始 revision、merge 打戳、graph revision 延后推进、target-only 节点保持旧值、source revision 被忽略、`build_sub_graph` 重置 revision。
  - `recipe_graph rejects cyclic merges without changing the graph`：失败 merge 不改变 revision 或邻接。
  - 编译期断言：`revision_type`/`initial_revision`、node `revision()`、graph `revision()`/`advance_revision()`、`desc::recipe` aggregate/字段类型/params 三态、`recipe_definition` accessor、node payload、graph 不可复制/移动、build/merge/erase 签名。
- `test/format_decoder_test.cpp`（6）：Describe 聚合/标量/容器/optional/enum、缺失字段默认值、未知字段、类型/范围/枚举错误、自定义特化、source 分派、未启用格式的 `unsupported_format`；启用 JSON 时覆盖 `json_reader` 的真实解析路径。
- `test/recipe_json_test.cpp`（10）：有效配置、stream/file、语法/根 schema 错误、required/type 错误、结构化解码边界（unknown field 忽略）、optional 默认、编码往返、optional params 编码、文件错误。重复 JSON key 的 last-wins 行为当前没有专门用例，见 [recipe-todo.md](recipe-todo.md) R8。
- `test/resource_model_test.cpp` 的 manager 用例覆盖 desc→definition 的语义校验（重复 target、空依赖名、重复 URI、自依赖、producer 查找、params 解码）。

## 8. 已知限制

- revision 已实现；graph/definition 不保存内容身份或持久化版本。
- `merge_sub_graph` 的 revision 是“最近一次 graph 写入”标记，不是内容 diff；plan 子图的完整闭包节点都会被重新打戳，即使其 definition 未变化。
- `erase_node` 只有声明；候选图删除/级联清理不可用。
- `desc::recipe` 没有 source/priority/cache/weight/declaration path 字段；stage/候选子图 API 不存在。
- YAML/XML 只有枚举和 `unsupported_format` 路径。
- JSON 重复 key last-wins；诊断没有 JSON pointer（`path` 为空）；unknown field 忽略。
- `merge_sub_graph` 预检后 apply 只给 basic guarantee；没有 `TODO(transaction)` 的原子回滚。
- **topology-only source 邻接**：预检阶段对“目标已存在 + source 无 definition”的节点采用目标旧出边，但 apply 阶段仍会遍历 source 节点的边并 `add_dependency`。如果 source 的 topology-only 边与目标旧邻接冲突（例如同名边或重复依赖节点），apply 会抛 `std::logic_error`，与“保留目标邻接”的预期不完全一致。当前 load plan 的每个子图节点都有 definition，因此 commit 路径不会触发；修复见 [recipe-todo.md](recipe-todo.md) R7。
- 图没有拓扑序 API；load plan 自己用 Kahn 生成 order。
- `build_sub_graph`/`merge_sub_graph` 的复杂度是 O(V+E)，大图频繁全量合并需要 profile。
