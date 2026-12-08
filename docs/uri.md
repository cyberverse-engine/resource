# resource URI 身份层架构与 TODO

> 状态：URI 身份层已实现。精确文本解析、进程级 intern、32 位 uno（64 位计数器分配）、编译期字面量、`kind` 目录、错误分类与流输出均可用；注册表已从单锁重构为 128 个独立分片，单线程读路径与并发读写 benchmark 已通过。
>
> 头文件：[uri.hpp](../src/cyberverse/resource/uri.hpp)、[uri_literal.hpp](../src/cyberverse/resource/uri_literal.hpp)、[uno.hpp](../src/cyberverse/resource/uno.hpp)、[kind.hpp](../src/cyberverse/resource/kind.hpp)、[error.hpp](../src/cyberverse/resource/error.hpp)、内部解析器 [detail/uri_syntax.hpp](../src/cyberverse/resource/detail/uri_syntax.hpp)  
> 实现：[uri.cpp](../src/cyberverse/resource/uri.cpp)（注册表与 handle）、[error.cpp](../src/cyberverse/resource/error.cpp)（错误分类）、[io.cpp](../src/cyberverse/resource/io.cpp)（流输出）  
> 测试：[uri_test.cpp](../test/uri_test.cpp)  
> Benchmark：[uri_benchmark.cpp](../benchmark/uri_benchmark.cpp)

一句话总结：**`uri` 是一个 16 字节、可平凡复制的身份 handle；文本在进程级注册表中按精确内容 intern，分片读写锁负责并发，同一文本永远得到同一 handle；`uri_literal` 在编译期完成同样的解析，不产生运行时解析开销。**

## 1. 目标与范围

URI 层只负责“身份”，不负责“数据”：

- 解析并精确匹配 URI 文本，不接受大小写折叠、别名或 URL 语义。
- 把每个唯一文本 intern 成一个进程级、生命周期覆盖整个进程的 handle。
- 用 32 位 uno（由 64 位计数器分配）提供紧凑、跨线程唯一的资源表 key。
- 在编译期校验字面量，运行时字面量路径不重复解析。
- 提供与数据模型一致、可并发读的身份查询；与 `manager`、`asset_lease`、`asset_data` 的加载/发布/回收完全解耦。

明确不做：

- 不公开注册表的 lookup/erase/freeze API；注册、查找和生命周期策略都是 URI 层内部实现，不构成公共契约。
- 不做 case folding、legacy alias（`binding`、`buffer` 不再接受）、percent-decoding。
- 不支持 Unicode 或任意 URI 段字符；org/path 段字符集固定为 `[a-z0-9_-]`。
- 不提供 `data()`、`void*` 或任何 RTTI 访问入口。
- `uri` 参数按值传递，不新增 `const uri&` 参数。

## 2. 文件与公共 API

### 2.1 文件职责

| 文件 | 职责 |
| --- | --- |
| `uri.hpp` | `uri` handle、`make_uri` / `must_make_uri`、字面量注册模板、`uri_registry_size`、`std::hash<uri>` |
| `uri_literal.hpp` | `detail::fixed_string`、`uri_literal<Text>`、`_uri` 字面量 |
| `uno.hpp` | `uno = std::uint32_t` 与保留值 `no_uno` |
| `kind.hpp` | 资源 kind 枚举、`all_kinds`、`kind_from_string`、`to_string` |
| `error.hpp` / `error.cpp` | `errc` 枚举、`error_category()`、`make_error_code` |
| `detail/uri_syntax.hpp` | 无分配的 constexpr 解析器，运行时和字面量共用 |
| `uri.cpp` | 分片注册表、文本索引、uno 分配和 handle 访问器 |
| `io.cpp` | `operator<<`（`uri` 输出精确文本，`kind` 输出规范名） |

### 2.2 公共 API

| API | 语义 |
| --- | --- |
| `make_uri(std::string_view) -> std::expected<uri, std::error_code>` | 解析、校验、注册；重复文本返回同一 handle；无效文本返回第一个错误 |
| `must_make_uri(std::string_view) -> uri` | 同上，但失败抛 `std::system_error` |
| `make_uri(uri_literal<Text>) -> uri` | 使用编译期已完成校验的 kind/org/path，跳过运行时解析 |
| `uri_registry_size() noexcept -> std::size_t` | 当前 intern 条目数；分片汇总，条目不会回收，因此单调不减 |
| `operator<<(std::ostream&, uri)` | 写入精确 URI 文本；无效 handle 不写内容 |
| `uri::uno/is_valid/operator bool/kind/org/path/text/to_string/hash` | 只读身份查询；`hash()` 返回 uno |
| `uri::operator==` | 按注册对象比较；同一文本的重复注册相等，所有无效 handle 相等 |
| `std::hash<uri>` | 返回 `uri::uno()` |

`uri` 由 `const detail::uri_parts*` 与 `uno` 两个字段组成；在 64 位平台上为 16 字节，可平凡复制（布局守卫见 TODO）。默认构造的 handle 无效，`uno() == no_uno`，所有 accessor 返回空值/`kind::undefined`。

### 2.3 类型关系

```
make_uri(text)
  │
  ├─ detail::parse_uri_syntax(text)        // 无分配；失败返回 errc
  │
  └─ uri_registry::regist(kind, text, org, path)
       │
       ├─ hash = std::hash<string_view>(text)
       ├─ shard = hash & (k_shard_count - 1)
       ├─ shared_lock(shard): index.find({text, hash})       // 命中直接返回
       ├─ unique_lock(shard): 再次 find                     // 未命中
       ├─ next_uno_.fetch_add(1)                            // 64 位，拒绝 >= no_uno
       ├─ shard.parts.push_back(uri_parts{...})             // 稳定地址
       └─ shard.index.emplace({parts.back().text, hash}, &parts.back())
  │
  └─ uri{parts, parts->id}

make_uri(uri_literal<Text>)
  └─ detail::make_uri_from_parts(kind(), text(), org(), path())
       └─ 同一个 regist()，但跳过解析
```

## 3. URI 文本与 kind

### 3.1 语法

接受形式只有一种：

```
@kind/org/path
```

规则：

- 必须以 `@` 开头。
- `kind` 必须是 `resource::kind` 目录中真实存在的 lower-case 规范名；`undefined` 不算资源 kind。
- `org` 非空，字符集为 `[a-z0-9_-]`。
- `path` 由一个或多个非空段组成，段之间用 `/` 分隔；每段字符集同样为 `[a-z0-9_-]`。
- 不进行任何大小写折叠、别名、编码或规范化；匹配是逐字节精确的。
- 非法字符包括大写字母、空格、`.`、`!`、`/` 产生的空段等。

示例：

```
@texture/demo/albedo             合法
@mesh/demo/cube/side             合法；path = "cube/side"
@texture/org/                    非法（缺少 path）
@@texture/org/path               非法（kind 含非法字符）
@texture/org/Path                非法（大写 P）
@binding/org/path                非法（未知 legacy kind）
```

### 3.2 解析顺序与错误

`detail::parse_uri_syntax` 在第一个错误处停止；`make_uri` 返回对应的 `errc`：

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
| `out_of_memory` | 枚举预留；当前 URI 分配失败直接抛 `std::bad_alloc`，不产生该错误码 |
| `too_many_uris` | 32 位 uno 空间耗尽（64 位计数器已不小于 `no_uno`），无法再分配 id |

错误码枚举的值是稳定的，不允许重排或复用；`error_category()` 的名称是 `"cyberverse resource"`。

### 3.3 kind 目录

`kind` 是 append-only 的规范目录，分为渲染交接 kind（`pso`、`srb`、`texture`、`cpu_buffer`、`gpu_buffer`）和通用资产 kind（`mesh` 到 `binary`）。

- `kind::undefined == 0`，只用于无效 handle 和工具枚举。
- `kind_from_string` 只做精确 lower-case 匹配；`"undefined"` 可被工具解析，但 URI 解析器明确拒绝。
- `to_string(kind)` 返回规范名；未知值返回 `"undefined"`。
- 新增 kind 只能追加到 `all_kinds`/枚举末尾，不能复用旧值。

## 4. 编译期 URI 字面量

- `detail::fixed_string<N>` 把字符串字面量作为类模板参数携带，`view()` 去掉结尾的 null。
- `uri_literal<Text>` 在实例化时调用 `parse_uri_syntax`，结果保存在 `static constexpr` 成员中；无效文本触发 `static_assert`，连类型都无法命名。
- `"@texture/org/path"_uri` 与 `uri_literal<"@texture/org/path">` 是同一类型；使用 `literals` 命名空间。
- 字面量提供静态 `text/kind/org/path` 与隐式 `string_view` 转换。
- `make_uri(uri_literal<Text>)` 只调用内部 `make_uri_from_parts`，把编译期已校验的组件直接送入注册表，不再做运行时解析。

```cpp
using namespace cyberverse::resource;
using namespace cyberverse::resource::literals;

constexpr auto literal = "@mesh/demo/cube"_uri;
static_assert(literal.kind() == kind::mesh);

const uri mesh = make_uri(literal);     // 无运行时解析
const uri same = must_make_uri(literal.text());
assert(mesh == same);
```

`test/uri_literal_invalid.cpp` 是编译失败测试：不合法字面量必须让编译器报错；CTest 中的 `uri_literal_compile_fail` 期望编译失败。

## 5. 进程级注册表架构

### 5.1 分片布局

注册表是函数内静态对象，进程生命周期内存在：

```
uri_registry
 ├── shard[0]      shared_mutex + deque<uri_parts> + unordered_map<registration_key, uri_parts*>
 ├── ...
 ├── shard[127]
 └── atomic<uint64_t> next_uno_
```

- `k_shard_count == 128`，2 的幂，用 hash 低位掩码选片。
- `uri_registry_shard` 使用 `alignas(64)`，避免相邻分片的 mutex、map、deque 状态互相 false sharing。
- 每个分片独立加锁；不同分片上的锁互不阻塞，写路径仍共享一个原子 uno 计数器。
- `parts` 是 `std::deque<detail::uri_parts>`：插入不移动已有元素，`uri` 保存的指针在进程内始终有效。
- `index` 是 `unordered_map<registration_key, uri_parts*>`；`registration_key` 携带 `string_view` 和预计算 hash，hasher 直接返回 hash，避免对同一文本二次计算。
- 相同文本必然路由到同一分片，因此 dedup、`operator==`（指针相等）和 handle 身份都不受影响。hash 只用于选片和索引加速，最终身份由完整文本比较决定；hash 碰撞不会合并不同文本。

`detail::uri_parts` 是内部不可变载荷：

```cpp
struct uri_parts {
  resource::kind kind;
  std::string text;
  std::string org;
  std::string path;
  uno id;
};
```

对外只暴露指针背后的只读 accessor，不暴露结构体本身；`uri_parts` 只定义在 `uri.cpp`，公开头仅前向声明。

### 5.2 插入路径

`regist` 的路径：

1. 计算一次 `std::hash<std::string_view>`，选分片，构造 `registration_key{text, hash}`。
2. 取分片 `shared_lock` 查索引；命中直接返回已有 parts。
3. 释放 shared lock，取同一分片 `unique_lock`。
4. 持有 unique lock 再查一次：另一个线程可能已经完成插入，直接返回其 parts。
5. `next_uno_.fetch_add(1)` 预留 id；`id >= no_uno` 返回 `too_many_uris`。
6. 把 `uri_parts` 追加到该分片的 deque；deque 地址稳定。
7. 向索引 `emplace`；成功返回 parts 指针，失败则回滚刚追加的 deque 元素。
8. `uri` 构造为 `uri{parts, parts->id}`。

索引插入失败的回滚保证不会留下可见的半成品；`bad_alloc` 仍按原有语义传播。id 在 deque 追加前预留，因此如果追加或索引插入失败，可能留下一个未使用的 id 空洞；`uri_registry_size()` 统计的是条目数而不是最大 id + 1。

### 5.3 uno 分配与句柄身份

- `uno = std::uint32_t`，`no_uno = UINT32_MAX`，`no_uno` 永不分配给真实 URI。
- 分配源是 `std::atomic<std::uint64_t> next_uno_`；64 位计数器保证在 32 位 uno 空间耗尽之前不会回绕，之后所有预留都返回 `>= no_uno` 并失败。
- 正常情况下 id 从 0 开始紧凑递增；并发下分配顺序由原子操作决定，不保证与线程可观察的注册顺序一致；失败注册可能留下空洞。
- `uri::uno()` 是 handle 中保存的 id；`uri::hash()` 和 `std::hash<uri>` 都直接使用它。`uri` 不是数组下标，id 不保证连续，不能假设 `uri_registry_size() == max(uno) + 1`。
- `uri_registry_size()` 逐分片取 shared lock 累加 `parts.size()`；并发调用可能观察到不同分片的组合，而不是一个全局瞬时快照；条目从不回收，因此计数单调不减。

### 5.4 内存与生命周期

- 注册表没有 erase/freeze API；每个唯一文本及其 `uri_parts` 活到进程结束。
- 同一文本重复 `make_uri` 不新增条目，只返回现有 parts 指针。
- `uri` 的 pointer 是 parts 地址，`uno` 是 id；复制/移动/析构 handle 不触碰注册表。
- 注册表本身在第一次注册时构造，进程退出时销毁；不保证析构期间还有其他线程调用 URI API（与普通静态对象一致）。

## 6. 并发模型与不变量

| 对象/路径 | 同步方式 | 说明 |
| --- | --- | --- |
| `uri` handle 复制、比较、accessor | 无锁 | handle 是值类型；指向的 `uri_parts` 构造后不可变 |
| `shard.index` / `shard.parts` 读 | 分片 `shared_lock` | `find_in_shard` 不加锁，调用方必须持锁 |
| 新文本注册 | 分片 `unique_lock` | 同分片写串行；不同分片并行 |
| 同一文本并发注册 | 分片 unique + recheck | 一个线程插入，其他线程返回同一 parts，不产生重复条目 |
| `next_uno_` | `std::atomic<std::uint64_t>` relaxed fetch_add | 写路径唯一的全局共享状态；读路径不访问 |
| `uri_registry_size()` | 逐分片 `shared_lock` | 汇总计数，不是跨分片瞬时快照 |
| 注册表生命周期 | 函数内 static | 进程级；没有 freeze/erase |

必须保持的不变量：

1. 同一精确文本对应同一 `uri_parts` 指针，因而 `uri` 相等且 uno 相同。
2. 不同文本的 uno 唯一；`no_uno` 永不分配。
3. 索引 key 指向的 `string_view` 在注册表生命周期内有效；分片 deque 不移动已有元素。
4. 索引只在持分片 unique lock 时修改；读只在 shared lock 下进行。
5. `uri_registry_size()` 统计真实条目；不代表 id 的连续性。
6. 一个 `uri` handle 在注册表销毁前始终可安全读取其文本/kind/org/path；handle 本身不拥有注册表。

并发测试覆盖：同一文本多线程 dedup、不同文本并发注册（唯一 uno、同一 handle、size 增量精确）、并发读写混合、`uri_registry_size` 的条目统计。TSan 的 `[uri]` 测试已通过。

## 7. 性能与 benchmark

Benchmark 位于 [uri_benchmark.cpp](../benchmark/uri_benchmark.cpp)，Google Benchmark v1.9.5，Release 构建。覆盖：

- 单线程读：accessor、`to_string`、已注册文本 `make_uri`、`unordered_map<uri, ...>` 查找；
- 单线程写：从未注册文本的 `must_make_uri`；
- 多线程（`ThreadRange(1, 8)`）：accessor、注册表文本查找、uri-keyed map 查找、新文本注册、混合读写。

写 benchmark 固定 `->Iterations(2048)`：注册表不释放条目，每次计时的迭代必须使用预生成的、从未注册的文本；否则会退化为读路径。

当前参考数据（Apple M3 Pro，12 核，Release，5 次重复的中位数）：

| 场景 | 优化前 | 当前 |
| --- | ---: | ---: |
| 单线程 accessor 扫描 4096 个 URI | 14.2 µs | 14.9 µs |
| 单线程 `to_string`（4096 次） | 90.0 µs | 78.9 µs |
| 单线程已注册文本查找 | 225.5 µs | 222.3 µs |
| 单线程 `unordered_map<uri, ...>` 查找 | 7.92 µs | 7.90 µs |
| 单线程注册新 URI | 150 ns | 149 ns |
| 8 线程注册新 URI | 18.8 µs/op | 0.745 µs/op |
| 8 线程已注册文本查找 | 4.03 M/s | 46.45 M/s |
| 8 线程混合读写 | 23.9 µs/op | 1.055 µs/op |
| 8 线程 uri-keyed map 查找 | 3.35 G/s | 3.57 G/s |

解释与取舍：

- 单个全局 `shared_mutex` 在并发写时出现 convoy；分片后不同文本的注册/查找不再经过同一把锁，写路径只剩一个原子计数器。
- 分片数在 32、64、128、256 之间实测后选为 128：32 的写入争用仍明显，256 的全量扫描 locality 更差；128 取得较好平衡。
- 8 线程全量 accessor 从约 1.94 G/s 降至约 1.63 G/s：`uri_parts` 分散在 128 个分片 deque 中，全量扫描的 locality 变差；单线程 accessor 仅约 +5%。这不是 handle 读路径的额外加锁，而是内存布局的代价。
- 同一文本的热点写入仍会串行到单个分片；同一文本的热点读取共享该分片的 read lock。当前 benchmark 使用不同文本，见 TODO。

运行方式（详见 [README 的 Benchmarks 一节](../README.md#benchmarks)）：

```bash
cmake -S . -B /tmp/cyberverse-resource-benchmark \
  -DCMAKE_BUILD_TYPE=Release \
  -DCYBERVERSE_RESOURCE_BUILD_TESTS=OFF \
  -DCYBERVERSE_RESOURCE_BUILD_BENCHMARKS=ON
cmake --build /tmp/cyberverse-resource-benchmark -j 8
/tmp/cyberverse-resource-benchmark/benchmark/cyberverse_resource_benchmarks
```

## 8. 使用示例

```cpp
using namespace cyberverse::resource;
using namespace cyberverse::resource::literals;

// 运行时构造：失败返回 expected，不抛异常。
const auto maybe_uri = make_uri("@texture/demo/albedo");
if (!maybe_uri) {
  // maybe_uri.error() == make_error_code(errc::...)
  return maybe_uri.error();
}
const uri texture = *maybe_uri;

// 必须成功时抛 std::system_error。
const uri mesh = must_make_uri("@mesh/demo/cube");

// 编译期校验：无效文本在编译期失败。
constexpr auto literal = "@material/demo/default"_uri;
const uri material = make_uri(literal);
static_assert(std::is_same_v<std::remove_cv_t<decltype(literal)>,
                             uri_literal<"@material/demo/default">>);

// 作为资源表 key；hash 就是 uno。
std::unordered_map<uri, int> table;
table[texture] = 1;
table[mesh] = 2;
assert(table.find(must_make_uri("@texture/demo/albedo")) != table.end());

// 输出精确文本；无效 uri 输出空。
std::cout << texture << '\n';
```

## 9. TODO

### 9.1 近期（P0：补足契约与可观测性）

- [ ] **布局与平凡复制守卫**：在测试中加入布局断言（64 位平台上 16 字节，可用 `sizeof(uri) == 2 * sizeof(void*)` 表达 pointer+uno 两字设计）和 `std::is_trivially_copyable_v<uri>`，防止后续字段变更破坏文档承诺。
- [ ] **字面量路径 benchmark**：当前写 benchmark 走 `must_make_uri`；补一个 `make_uri(uri_literal)` 的固定字面量注册/查找对比，确认跳过解析的收益。
- [ ] **热文本争用 benchmark**：现有写 benchmark 使用不同文本；增加“所有线程反复注册/查询同一文本”的 workload，量化单分片 read/write lock 的争用。
- [ ] **sanitizer 固化**：把 `[uri][thread]` 的 TSan 运行加入开发/CI 脚本；当前为手工命令。ASan/UBSan 已覆盖常规测试。
- [ ] **`errc::out_of_memory` 决策**：该枚举当前未产生（分配失败直接传播 `std::bad_alloc`）。需要决定是保留为预留值、在文档中明确，或将分配失败映射到该错误码；枚举值必须保持稳定，不能重排。

### 9.2 性能与架构（P1：需 benchmark 驱动）

- [ ] **恢复全量扫描 locality**：评估把 `uri_parts` 放回单一 append-only arena，仅分片 index/lock；写入仍可并行，但 arena 的分配权和失败回滚策略需要设计（孤儿条目是否能接受）。目标是把 8 线程 accessor 从约 1.63 G/s 恢复到 1.9 G/s 量级。
- [ ] **lock-free 读路径**：评估每分片 atomic open-addressing 表 + writer mutex，替代 `shared_mutex`；需要 resize、旧表回收（hazard/epoch）和 TSan 证明。只有分片后读写仍被锁限制时才推进。
- [ ] **分片数平台化验证**：128 是当前 Darwin/8 线程实测值；在 16/32 线程、Linux/Windows 和真实加载 profile 上复测，决定是否保持固定常量或引入受控配置。
- [ ] **`std::shared_mutex` 跨平台行为**：验证 Linux/Windows 的读者/写者公平性与写路径性能；当前分片数和锁选择以 Darwin 实测为依据，其他平台可能需要不同的分片策略。
- [ ] **`uri_registry_size()` 一致性**：当前逐分片汇总，不是全局瞬时快照；若上层需要严格快照，需要额外的全局版本/计数器，先确认是否真的需要，避免给写路径增加原子争用。
- [ ] **热点 URI 缓存策略**：如果真实 workload 反复查询少数 URI，评估线程本地缓存或更细的读路径；任何方案必须保持同一文本 → 同一 parts 指针和 dedup 语义。
- [ ] **`too_many_uris` 边界验证**：2^32 个 URI 无法在测试中实际耗尽；可通过内部测试 seam 或在文档中明确该边界不可达，不建议为了测试引入公开 API。

### 9.3 需要设计评审、当前明确不做

- [ ] **注册表 erase / freeze / compaction**：当前策略是 process-lifetime，不提供公开回收 API；若长生命周期编辑器需要释放内存，必须先修改 `resource/AGENTS.md` 的设计约束并单独评审，不能直接把 API 加到 URI 层。
- [ ] **大小写折叠、legacy alias、Unicode、percent-decoding**：当前精确语法是有意设计；只有产品明确要求时才改，且必须保持已有合法文本的身份不变。
- [ ] **RTTI / `void*` / raw parts 访问**：`uri` 和内部 parts 不提供 raw 访问；RTTI-free probe 继续保留。
- [ ] **`const uri&` 参数**：继续按值传递；仅复制构造/赋值和按引用暴露元素的视图/迭代器例外。
- [ ] **把加载/lease/manager 语义下沉到 URI 层**：URI 只做身份；资源加载和生命周期属于数据模型。

## 10. 维护清单

修改 URI 层时同步检查：

1. `resource/AGENTS.md`：注册表锁定策略、uno 语义、“不暴露 lookup/erase/freeze”约束。
2. `resource/README.md`：公共 API、`uno` 语义、benchmark 入口。
3. 工作区根 `CLAUDE.md` 的 resource 小节：引擎级 URI 事实。
4. `test/uri_test.cpp`：语法、拒绝路径、literal、并发与尺寸/生命周期契约。
5. `benchmark/uri_benchmark.cpp`：读写、并发和布局相关性能变化。
6. 本文件：架构图、当前分片数/性能数据、TODO 状态。

测试必须在 `/tmp` 下构建和运行；benchmark 使用 Release 构建并在 `/tmp` 下运行，不要向仓库写入构建产物。
