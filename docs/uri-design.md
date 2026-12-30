# URI 身份层设计

> 模块：URI 身份（`uri` / `uri_literal` / `uno` / `kind` / `errc`）
>
> 实现现状见 [uri-module.md](uri-module.md)；剩余工作见 [uri-todo.md](uri-todo.md)；项目总体设计见 [overall-design.md](overall-design.md)。

## 1. 目标与非目标

URI 层只负责“身份”，不负责“数据”：

- 解析并精确匹配 URI 文本；不做大小写折叠、别名、URL 语义或 percent-decoding。
- 把每个唯一文本 intern 成一个进程级、生命周期覆盖整个进程的 handle。
- 用 32 位 `uno` 提供紧凑、跨线程唯一、可作资源表 key 的编号。
- 在编译期校验字面量；运行时字面量路径不重复解析。
- 提供与数据模型一致、可并发读的身份查询；与 `manager`、anchor 和 owner-only slot table 的加载/发布/回收完全解耦。

明确不做：

- 不公开注册表的 lookup/erase/freeze API；注册、查找和生命周期策略都是 URI 层内部实现，不构成公共契约。
- 不做 case folding、legacy alias（`binding`、`buffer` 不再接受）、percent-decoding。
- 不支持 Unicode 或任意 URI 段字符；org/path 段字符集固定为 `[a-z0-9_-]`。
- 不提供 `data()`、`void*` 或任何 RTTI 访问入口。
- `uri` 参数按值传递，不新增 `const uri&` 参数（语言要求的复制构造/赋值与按引用暴露元素的视图/迭代器除外）。

## 2. 身份模型

`uri` 是 **pointer + uno** 的 16 字节、可平凡复制的值类型：

```
uri
 ├─ const detail::uri_parts* parts_   // 指向注册表中不可变的已注册条目
 └─ uno uno_                          // 该条目的进程内唯一编号；无效 handle 为 no_uno
```

`detail::uri_parts` 是注册表内部不可变载荷（kind/text/org/path/id），定义在 `detail/uri_parts.hpp`，由 `uri.hpp` 与注册表实现共享，便于 handle accessor 内联。设计约束：

- 同一精确文本 ⇒ 同一个 `uri_parts` 指针 ⇒ `uri` 相等且 uno 相同。
- `operator==` 只比较 parts 指针；不同文本不会因为 hash 碰撞而合并。
- `hash()` 返回 uno；`std::hash<uri>` 也返回 uno。uno 是首选数据键，但不是数组下标：它唯一、但不保证连续或按注册时间排序。
- 无效 handle（默认构造）所有 accessor 返回空值/`kind::undefined`，所有无效 handle 相等。
- handle 不拥有注册表；注册表在进程生命周期内存在，因此 handle 的 parts 指针始终有效。

设计理由：

- 指针身份让相等、哈希、查表都变成 O(1)，且不需要在每次访问时回查注册表。
- intern 让“同一文本一个身份”成为全局保证，避免相同 URI 在 manager/anchor set/recipe graph 中产生不同 key。
- 把 uno 与 parts 分开，使消费者既能用紧凑整数做表 key，又能直接读取文本/kind/org/path。

## 3. 语法与 kind

唯一接受的形式：

```
@kind/org/path
```

规则：

- 必须以 `@` 开头。
- `kind` 必须是 `resource::kind` 目录中真实存在的 lower-case 规范名；`undefined` 不算资源 kind。
- `org` 非空，字符集为 `[a-z0-9_-]`。
- `path` 由一个或多个非空段组成，段之间用 `/` 分隔；每段字符集同样为 `[a-z0-9_-]`。
- 不进行任何大小写折叠、别名、编码或规范化；匹配逐字节精确。
- 非法字符包括大写字母、空格、`.`、`!`，以及 `//` 或以 `/` 结尾产生的空段。

示例：

```
@texture/demo/albedo             合法
@mesh/demo/cube/side             合法；path = "cube/side"
@texture/org/                    非法（缺少 path）
@@texture/org/path               非法（kind 含非法字符）
@texture/org/Path                非法（大写 P）
@binding/org/path                非法（未知 legacy kind）
```

`kind` 是数值稳定的规范目录：

- `kind::undefined == 0`，只用于无效 handle 和工具枚举；URI 解析器拒绝它。
- 引擎交接 kind：`shader_binding_layout`、`texture`、`cpu_buffer`、`gpu_buffer`；其中 `cpu_buffer` 由 resource 定义，GPU-backed kinds 由 render-core 实现；通用资产 kind：`mesh` 到 `binary`；pipeline kind：`graphics_pipeline`、`compute_pipeline`，追加在 `binary` 之后，使用 `graphics_pipeline` 区分 graphics/compute pipeline。
- 枚举没有保留数值间隙：`undefined = 0`、`shader_binding_layout = 1`，其余 kind 依目录顺序连续递增。旧名称 `pso` 仍不被接受；此后新增 kind 只追加到末尾，不引入显式跳值。
- `kind_from_string` 只做精确 lower-case 匹配；`"undefined"` 可被工具解析，但不构成资源 kind。
- 枚举值只能追加，不能重排/复用；`to_string(kind)` 返回规范名，未知值返回 `"undefined"`。

## 4. 编译期字面量

- `detail::fixed_string<N>` 把字符串字面量作为类模板参数携带，`view()` 去掉结尾 null。
- `uri_literal<Text>` 在实例化时调用与运行时相同的 constexpr 解析器，结果保存在 `static constexpr` 成员中；无效文本触发 `static_assert`，连类型都无法命名。
- `"@texture/org/path"_uri` 与 `uri_literal<"@texture/org/path">` 是同一类型；使用 `literals` 命名空间。
- 字面量提供静态 `text/kind/org/path` 与隐式 `string_view` 转换。
- `make_uri(uri_literal<Text>)` 只把编译期已校验的组件送入注册表，跳过运行时解析；它仍然是**注册**操作，不是纯编译期常量。

## 5. 错误模型

`errc` 是 URI 解析/注册的统一错误域，枚举值稳定、append-only：

| `errc` | 触发条件 |
| --- | --- |
| `empty` | 文本为空 |
| `missing_prefix` | 第一个字符不是 `@` |
| `missing_type` | 缺少 kind 段 |
| `invalid_character` | kind/org/path 含 `[a-z0-9_-]` 之外的字符 |
| `unknown_type` | kind 名称不在目录中，或为 `undefined` |
| `missing_org` | 缺少 org 段 |
| `missing_path` | 缺少 path 段 |
| `empty_segment` | path 中出现空段（如 `a//b` 或结尾 `/`） |
| `out_of_memory` | 枚举预留；当前分配失败直接抛 `std::bad_alloc`，不产生该错误码 |
| `too_many_uris` | 32 位 uno 空间耗尽，无法再分配 id |

接口契约：

- `make_uri(std::string_view) -> std::expected<uri, std::error_code>`：失败返回第一个错误，不抛解析异常；分配失败传播 `std::bad_alloc`。
- `must_make_uri(std::string_view) -> uri`：失败抛 `std::system_error`（携带同一 error_code）。
- `make_uri(uri_literal)`：注册失败（目前只有 uno 耗尽）抛 `std::system_error`；分配失败传播 `std::bad_alloc`。
- `error_category()` 名称固定为 `"cyberverse resource"`。

`errc` 只表达身份层失败，不承载 load/update/producer 错误；后者通过 handle 或 `update_result` 表达。

## 6. 并发模型

设计目标：不同 URI 文本的注册和查找可以并行，同一文本的注册必须去重。

- 注册表按**精确文本 hash** 分片；每个分片独立加锁，分片之间互不阻塞。
- 已注册文本的查找只取该分片的 shared lock，是热路径。
- 未命中时取同一分片的 unique lock 并二次查找，解决并发注册同一文本的竞争。
- uno 来自一个进程级原子计数器；它是写路径唯一的全局共享状态，读路径不访问。
- 插入过程中如果索引分配失败，已追加的 payload 必须回滚，不能留下不可见的半成品。
- 注册表没有 erase/freeze；`uri_registry_size()` 是逐分片汇总，不保证全局瞬时快照，但条目数单调不减。

锁/生命周期不变量：

1. 同一精确文本对应同一 `uri_parts` 指针，因而 `uri` 相等且 uno 相同。
2. 不同文本的 uno 唯一；`no_uno` 永不分配。
3. 分片存储中已有元素的地址在进程内稳定；索引 key 指向的文本在注册表生命周期内有效。
4. 索引只在持分片 unique lock 时修改；读取在 shared lock 下进行。
5. `uri_registry_size()` 统计真实条目，不代表 id 的连续性。
6. 一个 `uri` handle 在注册表销毁前始终可安全读取其文本/kind/org/path；handle 本身不拥有注册表。

## 7. 与数据模型的边界

URI 层只提供身份，不感知：

- manager 的 slot、lease、generation、load coordinator；
- recipe graph、load plan、producer；
- 文件系统、渲染器、平台。

数据模型把 `uri` 当作不可变的 map key 和 graph 节点身份；它不修改、不回收、不冻结注册表。任何“释放 URI 内存”“按 URI 反注册”“大小写归一化”的需求都必须先修改本设计与 `resource/AGENTS.md` 的约束，不能在数据模型层绕过。

## 8. 设计决策与理由

| 决策 | 理由 |
| --- | --- |
| 精确文本 + 无规范化 | 资源身份必须跨进程、跨工具稳定；隐式归一化会让“同一资源”难以审计 |
| 进程级 intern + 永久生命周期 | 让 handle 成为稳定身份；避免引用计数和跨模块所有权问题 |
| pointer + 32 位 uno | 读路径 O(1)，同时保留紧凑整数 key；16 字节便于按值传递 |
| kind 目录内嵌在 URI 文本 | 让 kind 成为身份的一部分，避免“同一 path 不同 kind”的歧义；解析期即可校验 |
| 分片读写锁 | 单把全局锁在并发注册时产生 convoy；分片后不同文本互不阻塞 |
| 编译期字面量 | 常量和配置写死的 URI 不应在运行时重复解析；错误应尽早暴露 |
| 不暴露 registry API | 注册表是身份实现的私有细节；公开 erase/freeze 会引入悬空 handle 与生命周期协议 |

## 9. 不变量清单

1. 同一精确文本 ⇒ 同一 handle/uno；不同文本 ⇒ 不同 uno。
2. `no_uno` 永不分配给真实 URI；无效 handle 的 `uno() == no_uno`。
3. `uri` 是 16 字节、trivially copyable 的值类型；复制/移动/析构不触碰注册表。
4. 注册表条目永不回收；`uri_registry_size()` 单调不减。
5. 所有 URI accessor 对无效 handle 返回空值/`kind::undefined`，不崩溃。
6. 解析器是运行时与字面量共享的单一语法来源；两边的接受/拒绝集合必须一致。
7. `kind` 目录从 `undefined = 0` 起连续编号；新增 kind 追加到 `all_kinds`/枚举末尾，不设置保留值间隙。
