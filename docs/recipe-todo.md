# Recipe 描述与图 TODO

> 模块：Recipe 描述与图（`desc::recipe`、producer params、格式解码/导入、`detail::recipe_definition`、`detail::recipe_node`/`recipe_graph`）
>
> 设计见 [recipe-design.md](recipe-design.md)；实现现状见 [recipe-module.md](recipe-module.md)。
>
> 优先级：**P0** 阻塞主线；**P1** 功能；**P2** 按需/优化。已完成项不在此列出。

## P0/P1：Stage、候选子图与 source update

### R1 Stage 接口与输入粒度

- **现状**：只有 `manager::spawn_upsert_recipe(span<const desc::recipe>)`；没有独立 stage、base snapshot 或 candidate subgraph 输出。
- **要做**：
  - 决定 stage 是独立 API 还是 `spawn_upsert_recipe` 的内部阶段；是否暴露 `manager::stage_recipes`。
  - 明确输入：单 recipe、source update、batch 还是都支持；建议 source/batch 为主，因为需要 ownership/removal。
  - 定义 base graph snapshot/epoch；stage 结果持有稳定 base。
- **验收**：stage 不 commit、不发布；相同输入/相同 base 产生确定候选；base 失效时明确失败/重建。

### R2 Candidate subgraph 输出

- **要做**：输出分层：
  - graph delta（新增/修改/删除节点与边）；
  - execution closure/plan（dirty/load/materialized inputs/order）；
  - pins（cache key、输入 any_value/instance 引用）；
  - affected terminals、revision、诊断/状态。
- **验收**：delta 与 execution plan 可分开使用；不把完整候选图当成 commit 载荷；commit 只应用 delta。

### R3 Stage 校验与错误模型

- **要做**：前置校验：URI/kind、重复依赖名、缺失依赖、环、dangling source、自依赖、未知 producer（可选）、role/terminal 规则；返回诊断列表而非只抛异常。
- **验收**：可静态发现的问题在 stage 报出；执行期失败保留为 runtime failure；错误码与 importer/decoder 错误分开。

### R4 Source update / ownership / removal

- **要做**：定义 source 删除/重命名/重复 URI/多 source 的语义；建议先单 owner，冲突失败；重命名按 ownership 规则处理（待定）。
- **验收**：删除 source 后依赖处理、terminal 可请求性、旧 instance 保留策略都有测试。

### R5 role/metadata-only 变更

- **要做**：role/priority 等不改变值身份/不应触发重新求值的变更只走 graph 元数据路径，不申请 dataflow 值锁；明确哪些字段属于 metadata。
- **验收**：role 变更不导致 cache 失效/重算；terminal 可请求性按预期变化。

### R6 节点删除

- **现状**：`recipe_graph::erase_node(uri)`/`erase_node(span)` 只有声明，无定义。
- **要做**：实现级联删除 dependents/边，或明确移除该接口；与 source removal 合并设计。
- **验收**：删除传递闭包、悬空边、正在使用节点、执行中节点都有明确行为。
- **备注**：当前测试只用 `decltype` 固定签名，不 odr-use。

### R7 `merge_sub_graph` 的 topology-only source 邻接

- **现状**：预检对“目标已存在 + source 无 definition”的节点采用目标旧出边，但 apply 仍安装 source 节点的边；冲突时抛 `std::logic_error`。详见 [recipe-module.md](recipe-module.md) 的已知限制。
- **要做**：明确语义并修复：要么 apply 跳过已存在 topology-only source 的边（与预检一致），要么预检采用 source 边并在冲突时返回 false；补测试覆盖“同名边/重复依赖节点/新边”。
- **验收**：预检与 apply 的邻接语义一致；冲突返回 false 且不改图，或接受 source 边后有明确文档与测试。
- **优先级**：P1（当前 load plan 不会触发，但 detail API 可触发）。

## P1：导入/解码补充

### R8 重复 JSON key 的 reader 检查

- **现状**：JSON adapter 是结构化解码器，unknown field 忽略；Boost.JSON DOM 把重复 key 折叠为最后一个值。`dependencies` 已是 name→dependency 的 map，因此重复 dependency name 就是重复 JSON key，无法在 `make_recipe_definition()` 阶段补救。
- **要做**：
  - 在 JSON reader/SAX 层检测每层对象重复 key（必须在 DOM 折叠前）；错误映射到 `recipe_errc` 诊断（source + JSON pointer）。
  - unknown field 维持当前“忽略”语义；不在 reader 中做 URI/name/role/producer 等语义校验。
  - 如需新增 `duplicate_key` 错误码，保持 `recipe_errc` 只表达 wire/import 失败，不承载 recipe 语义错误。
- **验收**：根对象、recipe、producer、嵌套 dependencies/params 中的重复 key 均失败且不误报数组元素；不与定义转换的语义校验重复。

### R9 JSON schema 扩展由 describe 元数据驱动

- **现状**：`desc::recipe` 的 `uri`/`role`/optional `dependencies`/`producer` 已由 Boost.JSON 内置 described-class decode/encode；`producer` 的 `id`/`version` 为 required，`params` 为 optional；`recipe.kind` 不存在，由 URI 派生。`source`、priority、cache policy、weight hint、declaration path 等字段仍未定。
- **要做**：
  - 明确首批新增字段（建议先 `source_id`/内容来源标识、priority、cache policy；weight/declaration path 按需），直接加在 `desc::recipe` 或对应子类型上并补 Boost.Describe 元数据。
  - 用类型表达 required/optional：非 optional 成员在 wire 中必填，optional 成员可缺省；不引入 JSON 默认值。
  - 统一解码器/编码器从描述元数据自动获得字段；不再新增手写 `parse_recipe`/`parse_producer` 分支。
  - 新增字段的语义检查仍放在 `make_recipe_definition()`；importer 只验证 JSON 形状/类型。
  - 同步 schema 版本/兼容策略、docs 和测试；`producer_params` 的 tag codec 保持不变。
- **验收**：字段有明确 required/optional 语义、合法范围、未知/缺失行为；新增字段只需改描述元数据/字段 trait 与测试；importer 与 manager 的字段使用点同步。

### R10 导入/解码测试补充

- 重复 key（根/recipe/producer/params）、YAML 同语义对照、文件→manager 流程、params 语法错误的 end-to-end。
- 大文件/深嵌套/超大数组/非法 UTF-8 的边界测试。
- 可选 fuzz/property：随机 JSON/YAML 子树与 decoder `T` 的往返/拒绝一致性。

## P2：按需/优化

### R11 YAML/XML adapter

- **现状**：`recipe_format` 保留 `yaml`/`xml`，只有 JSON reader/importer。
- **要做**：按现有 `desc/format/` 结构新增 reader/importer target；复用 `recipe_errc`/诊断类型；定义 XML 属性/重复元素、YAML anchor/tag 的映射规则。
- **验收**：同语义 JSON/YAML 配置导入到相同 `desc::recipe`/params；未启用格式返回明确错误。

### R12 decoder 类型覆盖扩展

- **现状**：已覆盖 bool、整数、float/double、string、vector、map、optional、described enum、public described aggregate。
- **剩余（按需求决定，不预做）**：`std::array`、`std::variant`、`std::filesystem::path`、chrono、私有 describe 成员、字段重命名/required 元数据、二进制/非文本参数。
- **验收**：每类都有正反例；不支持类型在编译期给出明确 `static_assert` 或解码期明确 `format_errc`。

### R13 importer/decoder 诊断细化

- **剩余**：decoder 目前只返回 `std::error_code`，没有字段路径/消息；importer 有 diagnostic，但缺 recipe URI/嵌套 params 的统一路径。
- **要做**：决定是否引入 `params_decode_error {code, path, message}`；保持 producer `load_params` 的错误码契约不变或明确升级。
- **验收**：嵌套字段错误能定位到 source + path；现有 `std::error_code` 调用方不被静默破坏。

## 待定决策

| # | 决策 | 选项/建议 |
| --- | --- | --- |
| 1 | stage 输入粒度与公共 API | 建议 source/batch 为主；是否公开 `manager::stage_recipes` 再评估 |
| 2 | multi-source / overlay | 先单 owner、冲突失败；overlay 作为后续显式设计 |
| 3 | node 删除/source removal | `erase_node` 级联与 source ownership 合并设计 |
| 4 | wire schema 扩展 | source/priority/cache/weight/declaration path 的字段与兼容策略 |

## 测试与维护

- **P0 stage**：候选子图/delta、缺失依赖/环/重复/source removal、base epoch 失效。
- **P1 import/decoder**：重复 key、YAML/XML 同语义、文件→manager、语法/深度/大小边界、fuzz/property。
- 实现某项后删除本文件对应条目，同步[recipe-module.md](recipe-module.md)、[recipe-design.md](recipe-design.md)、`README.md`、`resource/AGENTS.md`。
