# resource 剩余 TODO

> 最后更新：2026-12-10。本文只保留**未完成**工作；已完成的描述模型、typed decoder、JSON importer、acquire/update 的 plan/执行/提交/取消/进度不再逐项列出。当前实现见 [resource_model.md](resource_model.md)、[uri.md](uri.md)。
>
> 优先级：**P0** 阻塞下一阶段；**P1** 主线功能；**P2** 按需/优化/清理。
>
> 约定：每条 TODO 写清“要做什么、前置条件、验收方式”；未定决策集中放在 §11，避免散落在实现项里。

## 1. 描述与导入

当前 `desc::recipe`、`desc::producer_params`、`desc::params_decoder<T>`、`recipe_json` importer 已可用；本节只列剩余缺口。

> **已落实的解码/校验边界**：
> - JSON adapter 只做结构解码：校验 JSON 语法、`schema == 1`、required 成员的 JSON 类型、文档大小/深度/数量限制。unknown field 忽略，重复 JSON key 按 Boost.JSON 默认 last-wins。
> - `desc::recipe` 的 wire required 成员是 `uri`、`role`、`producer`；`dependencies` 可缺省为 `nullopt`。`producer` required 成员是 `id`、`version`；`params` 可缺省为 `nullopt`。
> - `producer_params` 使用自定义 `tag_invoke` 保留原始 JSON 片段；其余 `recipe`/`producer`/`recipe_dependency`/`recipe_role` 全部复用 Boost.JSON 内置 described-class/enum 转换，没有手写逐字段 decode/encode。
> - **所有 recipe 语义检查都在 `manager::make_recipe_definition()` / `spawn_upsert_recipe()`（即 desc::recipe → detail::recipe_definition 转换）中完成**：URI 有效性、空依赖名、重复/自依赖 URI、批量重复 recipe URI、producer 查找、参数绑定/解码、由 URI 派生 kind。importer 不重复这些检查。
> - D1/D2/D3 只描述上述边界之外仍未完成的工作。

### D1 基于 Boost.Describe 元数据的 canonical 序列化 [P0]

- **现状**：`recipe`/`producer`/`recipe_dependency` 的结构 decode/encode 已由 Boost.JSON 内置 described-class + `producer_params` tag codec 完成；`producer_params` 的 source 文本按原始 JSON 片段保存，canonical 字节、字段排序和 recipe hash 输入尚未实现。
- **要做**：
  - canonical writer 遍历同一份 `describe_members` 元数据，不维护第二份手写字段列表；required/optional 语义与 wire 一致。
  - `producer_params` 通过同一 tag codec 重新输出 canonical params；producer 看到的 source 文本保持原样。
  - 固定 key 排序、数字格式、bool/null、UTF-8 校验、重复 key 策略，以及 optional 字段的省略/`null` 表示。
  - 明确 canonical 结果只用于 hash/诊断，不改变 producer 参数语义。
- **前置**：D2 的重复 key/reader 策略；H1 的 hash 输入契约。
- **验收**：描述元数据新增字段时 canonical 自动覆盖；语义相同、书写顺序不同的 JSON 产生相同 canonical bytes；JSON/YAML 同语义配置产生相同结果；golden vectors 固定在测试中。

### D2 重复 JSON key 的 reader 检查 [P1]

- **现状**：JSON adapter 是结构化解码器，unknown field 忽略；Boost.JSON DOM 把重复 key 折叠为最后一个值。`dependencies` 已是 name→dependency 的 map，因此重复 dependency name 就是重复 JSON key，无法在 `make_recipe_definition()` 阶段补救。
- **要做**：
  - 在 JSON reader/SAX 层检测每层对象重复 key（必须在 DOM 折叠前）；错误映射到 `recipe_errc` 诊断（source + JSON pointer）。
  - unknown field 维持当前“忽略”语义；不在 reader 中做 URI/name/role/producer 等语义校验。
  - 如需新增 `duplicate_key` 错误码，保持 `recipe_errc` 只表达 wire/import 失败，不承载 recipe 语义错误。
- **验收**：根对象、recipe、producer、嵌套 dependencies/params 中的重复 key 均失败且不误报数组元素；不与 `make_recipe_definition()` 的语义校验重复。
- **备注**：dependency name 唯一性由 map key 保证；重复 JSON key 是唯一无法迁移到 definition 的问题。

### D3 JSON schema 扩展由 describe 元数据驱动 [P1]

- **现状**：`desc::recipe` 的 `uri`/`role`/optional `dependencies`/`producer` 已由 Boost.JSON 内置 described-class decode/encode；`producer` 的 `id`/`version` 为 required，`params` 为 optional；`recipe.kind` 不再存在，由 URI 派生。`source`、priority、cache policy、weight hint、declaration path 等字段仍未定。
- **要做**：
  - 明确首批新增字段（建议先 `source_id`/内容来源标识、priority、cache policy；weight/declaration path 按需），直接加在 `desc::recipe` 或对应子类型上并补 Boost.Describe 元数据。
  - 用类型表达 required/optional：非 optional 成员在 wire 中必填，optional 成员可缺省；不引入 JSON 默认值。
  - 统一解码器/编码器/canonical writer 从描述元数据自动获得字段；不再新增手写 `parse_recipe`/`parse_producer` 分支。
  - 新增字段的语义检查仍放在 `make_recipe_definition()`；importer 只验证 JSON 形状/类型。
  - 同步 schema 版本/兼容策略、docs 和测试；`producer_params` 的 tag codec 保持不变。
- **验收**：字段有明确 required/optional 语义、合法范围、未知/缺失行为；新增字段只需改描述元数据/字段 trait 与测试；importer 与 manager 的字段使用点同步。

### D4 YAML/XML adapter [P2]

- **现状**：`recipe_format` 保留 `yaml`/`xml`，只有 JSON reader/importer。
- **要做**：按现有 `desc/format/` 结构新增 reader/importer target；复用 `recipe_errc`/诊断类型；定义 XML 属性/重复元素、YAML anchor/tag 的映射规则。
- **验收**：同语义 JSON/YAML 配置导入到相同 `desc::recipe`/canonical params；未启用格式返回明确错误。

### D5 decoder 类型覆盖扩展 [P2]

- **现状**：已覆盖 bool、整数、float/double、string、vector、map、optional、described enum、public described aggregate。
- **剩余（按需求决定，不预做）**：`std::array`、`std::variant`、`std::filesystem::path`、chrono、私有 describe 成员、字段重命名/required 元数据、二进制/非文本参数。
- **验收**：每类都有正反例；不支持类型在编译期给出明确 static_assert 或解码期明确 `format_errc`。

### D6 importer/decoder 诊断细化 [P2]

- **剩余**：decoder 目前只返回 `std::error_code`，没有字段路径/消息；importer 有 diagnostic，但缺 recipe URI/嵌套 params 的统一路径。
- **要做**：决定是否引入 `params_decode_error {code, path, message}`；保持 producer `load_params` 的错误码契约不变或明确升级。
- **验收**：嵌套字段错误能定位到 source + path；现有 `std::error_code` 调用方不被静默破坏。

### D7 导入/解码测试补充 [P1]

- 重复 key（根/recipe/producer/params）、YAML 同语义对照、文件→manager 流程、params 语法错误的 end-to-end。
- 大文件/深嵌套/超大数组/非法 UTF-8 的边界测试。
- 可选 fuzz/property：随机 JSON/YAML 子树与 decoder `T` 的往返/拒绝一致性。

## 2. Recipe hash 与身份

### H1 定义 node hash 契约 [P0]

- **现状**：`asset_data::recipe_hash_` 仍是 `int` placeholder；graph/definition 没有 recipe hash、revision 或 hash 版本。
- **要做**：
  - 明确 hash 输入：`cache_domain`/URI、`kind`、producer id/version、canonical params、依赖 `{name, dependency_hash}`；明确 role/source/priority/weight/declaration path 是否进入 hash（建议 role 只影响 requestability，不进入 value hash）。
  - 递归定义 dependency hash；加入算法/版本前缀与 domain separation。
  - 固定算法与长度（建议 ≥128-bit，重要场景 256-bit）和碰撞处理。
- **前置**：D1 canonical writer。
- **验收**：golden vectors；依赖顺序/书写顺序不敏感；依赖 hash 变化使父 hash 变化；同一配置跨进程稳定。

### H2 hash 存放位置与生命周期 [P0]

- **要做**：决定 hash 存在 `recipe_definition`、`recipe_node` 还是独立 stage 结果；明确更新路径上如何计算、验证、失效。
- **验收**：graph/node/plan 中每个可执行节点都能拿到一致 hash；不存在“执行时重算导致 hash 漂移”。

### H3 hash / revision / generation 语义 [P0]

- **要做**：写清三者关系：
  - recipe hash = 内容身份（cache/dataflow key）；
  - node/config revision = 配置版本（若引入）；
  - publication generation = manager 发布 epoch。
- **验收**：docs、类型注释、测试与 `asset_data` 字段命名一致；不再用 `int` placeholder 表达 recipe 身份。

### H4 manual asset 的 value identity [P1]

- **现状**：manual asset 没有 recipe hash，dataflow/cache 无法判断内容等价。
- **要做**：选择稳定 content token/value id、进程内不可变约束，或显式“manual 总是不同版本”的保守语义。
- **验收**：manual dependency 在 dataflow 冲突和 cache 复用上的行为有测试与文档。

## 3. Stage、候选子图与 source update

### S1 Stage 接口与输入粒度 [P0]

- **现状**：只有 `manager::spawn_upsert_recipe(span<const desc::recipe>)`；没有独立 stage、base snapshot 或 candidate subgraph 输出。
- **要做**：
  - 决定 stage 是独立 API 还是 `spawn_upsert_recipe` 的内部阶段；是否暴露 `manager::stage_recipes`。
  - 明确输入：单 recipe、source update、batch 还是都支持；建议 source/batch 为主，因为需要 ownership/removal。
  - 定义 base graph snapshot/epoch；stage 结果持有稳定 base。
- **验收**：stage 不 commit、不发布；相同输入/相同 base 产生确定候选；base 失效时明确失败/重建。

### S2 Candidate subgraph 输出 [P0]

- **要做**：输出分层：
  - graph delta（新增/修改/删除节点与边）；
  - execution closure/plan（dirty/load/materialized inputs/order）；
  - pins（cache key、输入 any_value/instance 引用）；
  - affected terminals、hash/revision、诊断/状态。
- **验收**：delta 与 execution plan 可分开使用；不把完整候选图当成 commit 载荷；commit 只应用 delta。

### S3 Stage 校验与错误模型 [P0]

- **要做**：前置校验：URI/kind、重复依赖名、缺失依赖、环、dangling source、自依赖、未知 producer（可选）、role/terminal 规则；返回诊断列表而非只抛异常。
- **验收**：可静态发现的问题在 stage 报出；执行期失败保留为 runtime failure；错误码与 importer/decoder 错误分开。

### S4 Source update / ownership / removal [P0]

- **要做**：定义 source 删除/重命名/重复 URI/多 source 的语义；建议先单 owner，冲突失败；重命名按内容 hash 判断 ownership transfer。
- **验收**：删除 source 后依赖处理、terminal 可请求性、旧 instance 保留策略都有测试。

### S5 role/metadata-only 变更 [P1]

- **要做**：role/priority 等不改变 value hash 的变更只走 graph 元数据路径，不申请 dataflow 值锁；明确哪些字段属于 metadata。
- **验收**：role 变更不导致 cache 失效/重算；terminal 可请求性按预期变化。

### S6 节点删除 [P1]

- **现状**：`recipe_graph::erase_node(uri)`/`erase_node(span)` 只有声明，无定义。
- **要做**：实现级联删除 dependents/边，或明确移除该接口；与 source removal 合并设计。
- **验收**：删除传递闭包、悬空边、正在使用节点、执行中节点都有明确行为。

## 4. any_value、instance 与求值

### A1 `any_value` 模型 [P0]

- **现状**：只有 `asset_data`；没有中间值层、weight、hash、typed payload 之外的 evaluation 结果。
- **要做**：定义 `any_value`：kind、不可变 payload、`weight_bytes`、kind-checked cast；不持有 generation，不要求 create_kind；决定公开还是 detail 类型。
- **验收**：intermediate/terminal 都可 materialize same any_value；cache 可 pin；producer/loader 外部实现能拿到需要的类型信息。

### A2 `instance` 发布包装 [P0]

- **要做**：定义 terminal `instance`：any_value + create_kind + recipe_revision + generation；commit 时只构造轻量 wrapper，不复制 payload；已发布 instance 不可变。
- **验收**：generation 只在 commit 分配；发布前后 cast/读取语义一致；asset_set 可见性由 manager 锁保证。

### A3 求值流水线 [P0]

- **现状**：producer `execute` 直接返回 `shared_ptr<asset_data>`；没有 intermediate cache/any_value 层。
- **要做**：定义 stage→execution→any_value→（terminal commit）instance 的数据流；所有被求值节点 materialize any_value；intermediate 不进 manager asset 表。
- **验收**：terminal 与 intermediate 双角色节点可复用已发布 terminal 的 any_value，不隐式增加 demand；执行失败不发布。

### A4 terminal/intermediate 规则 [P1]

- **要做**：显式 role 规则：公开 `manager::acquire`/`asset_set::acquire` 只接受 terminal；intermediate 请求明确失败；terminal 作为依赖时复用已发布 instance，不隐式发布/加 demand。
- **验收**：role gating 测试；role 变更只影响 requestability，不影响 value hash。

### A5 求值/payload 扩展 [P2]

- **现状**：producer 基本是唯一求值路径；没有 recipe 表达式/payload 级求值。
- **要做**：按需定义 recipe payload/expression、producer 与 payload 的组合方式；避免提前把 cache/transaction 绑定到未定的 payload 模型。
- **验收**：有独立设计文档与最小测试，不与 any_value/instance 混淆。

## 5. Intermediate cache

### C1 key 与范围 [P1]

- **要做**：key 至少 `(cache_domain, uri, node_hash)`；明确 intermediate 默认进 cache、terminal 用已发布 instance/可选 cache 的策略。
- **验收**：同 hash 命中、不同 hash 不串用；manual asset 有独立身份规则。

### C2 数据结构与 pin [P1]

- **要做**：分片/分段 map、`shared_ptr<const any_value>` 持有、pin 生命周期（请求 admission→完成/取消）；queued pin 超时/配额。
- **验收**：pin 防止淘汰；请求取消释放 pin；缓存条目无泄漏。

### C3 字节预算与淘汰 [P1]

- **要做**：每个 any_value 的 `weight_bytes`；LRU + 字节预算为主，TTL 辅助；淘汰优先级：过期非 pinned → speculative → 普通 LRU；active hash set 只做辅助，不强制立即删。
- **验收**：预算不超限；命中率/淘汰指标可观测；大对象不会挤爆。

### C4 speculative / abandoned / in-flight [P1]

- **要做**：speculative pin、失败/取消后的清理；同 hash in-flight 去重；cache 未命中时等待/合并。
- **验收**：并发同 hash 只计算一次；失败不留下永久 pin；重试可复用已成功内容。

### C5 cache policy 与 commit [P2]

- **要做**：per-recipe cache policy（none/normal/expensive）；commit 成功不 promote key；terminal any_value 可选缓存；持久化 cache 单独设计。
- **验收**：cache policy 生效；失败 commit 的中间产物可被重试复用；cache 与 asset 发布语义不混淆。

### C6 cache 指标 [P2]

- hit/miss、in-flight 合并、pin/evict、字节占用、speculative、淘汰原因；与 F4 统一。

## 6. Dataflow 锁

### L1 读写集合 [P1]

- **要做**：`read = {(uri, hash)}`、`write = {(uri, hash)}`；write 包含 intermediate 和 terminal，不只是发布值；hash 必须在申请锁前可计算。
- **验收**：事务声明的读写集与 plan 实际访问一致；role/metadata-only 变更不进入值锁。

### L2 冲突矩阵与锁键 [P1]

- **要做**：按 URI 建立锁，记录 reader/writer 的 hash/version；同 URI 同 hash 可合并/读，不同 hash 串行；写-写不同 hash 有序；采用规范化顺序避免交叉等待。
- **验收**：冲突矩阵测试覆盖读读/读写/写写/同 hash/不同 hash；不出现读到未提交值。

### L3 等待、取消、公平性 [P1]

- **要做**：等待不阻塞 strand、不持 manager/cache 锁；可取消；超时/公平队列；等待后重新校验 base epoch/hash，必要时重建 candidate/重新申请锁。
- **验收**：长加载不饿死后续请求；取消等待不泄漏 pin；base 变化后旧 candidate 不会执行。

### L4 生命周期与外部源 [P1]

- **要做**：`shared_ptr<const any_value>` + pin 保证生命周期；所有写者参与协议；外部文件/网络源必须版本化（content hash/source lock/不可变快照）；manual asset 有 value identity。
- **验收**：shared_ptr 只解决生命周期，不承担版本语义；外部源变化能触发新 hash。

### L5 与 graph/manager 锁的关系 [P1]

- **要做**：dataflow 锁保护值/版本，graph 全局锁保护结构与 commit；锁顺序固定为 dataflow → cache pin → manager 大锁，永不反向；明确 commit 合并 delta 与 base epoch 校验。
- **验收**：不相交 graph commit 可与执行并行；重叠值串行；无锁顺序反转。

## 7. Load-gated transaction 与 commit

### T1 gated 范围与 failure domain [P0]

- **现状**：整个 `load_plan` 单 all-or-none failure domain；没有多 load closure、独立失败域或共享 intermediate 的提交归属。
- **要做**：定义 gated 范围（当前正在加载的节点）；决定多个 terminal/closure 是合并失败域还是允许隔离；共享 produced intermediate 必须有明确失败/提交语义。
- **验收**：部分成功 API 不提前暴露；失败域边界有测试；共享节点不会重复执行/重复发布。

### T2 事务流水线 [P0]

- **要做**：stage→admission→execution→commit 的顺序与锁边界；commit 只在 execution 成功后；update 应用 graph delta，acquire 只发布；预分配 commit 所需对象。
- **验收**：执行失败/取消不 commit；commit 失败不留半更新；执行期间不持 manager 大锁。

### T3 batch all-or-none 与失败分类 [P0]

- **要做**：用户取消/超时/外部 IO 失败是否使整个 batch 失败；区分“事务失败”和“单 terminal 可重试失败”；当前先保持 all-or-none。
- **验收**：每类失败有明确错误码与测试；不因单 terminal 失败产生部分可见发布。

### T4 旧 graph/old instance [P1]

- **要做**：commit 成功前旧 graph/instance 保持可见；失败/取消保留 last-known-good；未执行节点的 graph 变更随 batch 提交，后续加载失败按普通失败处理（在 gated 范围定义内）。
- **验收**：失败后 `get`/generation/asset_set 看到旧值；旧 instance 不被回收。

### T5 graph delta 与 base epoch [P0]

- **要做**：commit 基于当前 graph 校验 base epoch 并合并 delta；不能拿执行前整图快照覆盖执行期间其他不相交更新；校验失败重试/失败语义。
- **验收**：不相交更新可合并；重叠更新明确串行/失败；base epoch 变化有测试。

### T6 revision/generation/发布 [P0]

- **要做**：terminal 在 commit 分配唯一 generation；recipe revision 与 hash 解耦；wrapper shell 预构造/预分配，manager 锁内只 stamp + swap；批量 terminal 统一发布；跨 terminal 一致性。
- **验收**：commit 路径无不可恢复分配失败；generation 单调；发布后不可变；asset_set 观测一致。

### T7 commit 原子性与回滚 [P1]

- **要做**：graph apply/delta merge 目前是 basic guarantee；定义预分配、回滚或“先验证后交换”的提交事务；失败注入测试。
- **验收**：merge/发布失败不会留下半更新的 graph/slots；旧 graph 仍可用。

### T8 asset-data reaping [P2]

- **现状**：lease 释放只减 demand，slot/data 不回收。
- **要做**：零 demand 下的 data/slot 回收策略、与 commit/读锁的并发安全、reaping 指标。
- **验收**：不误删使用中的 data；长期运行内存不增长；测试覆盖 lease 释放/重新 acquire。

## 8. 失败、取消、重试与可观测性

### F1 失败分类与错误码 [P1]

- **要做**：统一 config/stage/plan/producer/execution/cancel/reaping 的错误域；稳定错误码；区分可重试与终态失败；错误消息/路径。
- **验收**：handle/asset_set/manager 的失败语义一致；测试覆盖每类。

### F2 取消语义 [P1]

- **现状**：coordinator 已支持 stop token、deferred cancel/admission 检查。
- **剩余**：等待 dataflow lock/cache pin 的取消；取消后 pin/临时 any_value/speculative cache 清理；取消与 commit 竞争。
- **验收**：取消不执行后续波、不 commit、不泄漏；等待阶段可取消。

### F3 重试/回退 [P1]

- **要做**：失败 job 的重试/backoff、旧 instance fallback、speculative 清理；重试时 hash/candidate 重算；不重放已成功节点。
- **验收**：瞬时失败可重试；永久失败不无限重试；旧值优先策略符合 T4。

### F4 可观测性 [P2]

- **要做**：指标：queue depth、active jobs、stage/plan 时间、producer 时间、cache hit/miss/evict/bytes、dataflow waits、失败分类、reaping；事件/日志/trace 关联 submission sequence/URI/hash。
- **验收**：关键路径可诊断；指标不改变热路径语义；文档列出字段。

### F5 进度 API [P2]

- **现状**：executor 有 per-wave 进度回调；公开 handle 的进度语义有限。
- **要做**：决定是否公开 progress/phase 查询；保持与取消/失败一致。
- **验收**：订阅/轮询不阻塞 coordinator；进度只前进不倒退。

## 9. API 清理与占位

- **P1 reload**：`load_request_kind::reload` 仍返回 `operation_not_supported`；决定实现或删除入口/枚举（避免永久占位）。
- **P1 `erase_node`**：见 S6；实现或移除声明。
- **P2 manager recipe 查询/编辑 API**：当前只有 upsert/acquire/get；按需求增加，不要暴露 graph。
- **P2 `asset_data` 迁移**：`recipe_hash_` 的 `int` placeholder 与 any_value/instance 的关系；决定替换/保留兼容。
- **P2 旧 TODO 清理**：实现某功能时删除对应 TODO 与过期 docs；避免 docs 与代码状态不一致。

## 10. 测试与文档

- **P0 hash**：canonical golden vectors、依赖顺序/内容变化、跨进程稳定、manual asset identity。
- **P0 stage**：候选子图/delta、缺失依赖/环/重复/source removal、base epoch 失效。
- **P0 transaction**：commit all-or-none、执行/提交失败注入、旧 instance 可见性、generation 单调、多 closure/共享 intermediate。
- **P0 any_value/instance**：materialize/复用、terminal-intermediate 双角色、payload 不可变、cast。
- **P1 cache**：pin/hit/miss/in-flight 合并、字节预算、LRU/TTL/speculative、失败/取消清理、并发。
- **P1 dataflow**：冲突矩阵、等待/取消/公平性、锁顺序、base 重校验、外部源版本化。
- **P1 import/decoder**：重复 key、YAML/XML 同语义、文件→manager、语法/深度/大小边界、fuzz/property。
- **P2 stress/长稳**：多 terminal 并发、cache 压力、reaping、manager/scheduler 生命周期。
- **P2 文档**：每项实现后同步 `resource_model.md`/`uri.md`/`AGENTS.md`/README，删除过期 TODO；文档只保留仍在进行的决策。

## 11. 待定决策

| # | 决策 | 选项/建议 |
|---|---|---|
| 1 | canonical 序列化与 hash 算法/长度 | 固定 writer + 域名分离 + 版本前缀；≥128-bit，重要场景 256-bit；先用 golden tests 固定 |
| 2 | hash 输入字段 | 建议：URI/kind/producer id+version/canonical params/依赖 hash；role/source/priority/weight 默认不进 value hash |
| 3 | stage 输入粒度与公共 API | 建议 source/batch 为主；是否公开 `manager::stage_recipes` 再评估 |
| 4 | multi-source / overlay | 先单 owner、冲突失败；overlay 作为后续显式设计 |
| 5 | any_value 公开程度 | 若外部 producer/loader 需要 cast/pin，至少公开只读 cast 与 identity；否则 detail |
| 6 | `asset_data` 与 instance | 决定 `asset_data` 变成 terminal instance 的 payload，还是保留兼容层；先定迁移路径 |
| 7 | gated 范围与 failure domain | 当前单 plan all-or-none；是否允许多 closure 隔离，共享 intermediate 归属需先定 |
| 8 | 批量提交失败策略 | 用户取消/超时/IO 失败是事务失败还是单 terminal 失败；当前保持 all-or-none |
| 9 | cache 预算/持久化 | LRU+字节预算+TTL 先做；persistent cache 与环境指纹后置 |
| 10 | dataflow 锁范围 | 建议覆盖所有值写者；role/metadata-only 走 graph 锁；manual/external source 需 identity |
| 11 | node 删除/source removal | `erase_node` 级联与 source ownership 合并设计 |
| 12 | terminal/intermediate 双角色 | 公开 acquire 只 terminal；terminal 作为依赖复用已发布 instance，不隐式 demand |
| 13 | 可观测性字段 | 是否需要公共 metrics API 或仅内部 diagnostics |

## 12. 建议实现顺序

1. **D1 canonical + H1/H2/H3 hash 契约 + tests**（所有 cache/dataflow 的前置）。
2. **S1/S2/S3/S4 stage、候选 delta、source update + T5 base/delta 校验**。
3. **A1/A2/A3/A4 any_value/instance/求值 + T6 revision/generation**。
4. **T1/T2/T3/T4 load-gated transaction、failure domain、旧 instance 语义**。
5. **L1-L5 dataflow 锁 + C1-C6 cache**（先锁协议，再接 cache；两者依赖 hash 与 any_value）。
6. **F1-F5 失败分类/重试/可观测性 + T7/T8 提交与 reaping**。
7. **P2 清理项、stress/fuzz、文档同步**。

每一步都应先确定 §11 对应决策，再实现最小 failure-domain/cancel 测试，避免把未定语义固化进公共 API。
