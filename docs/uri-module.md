# URI 身份层实现现状

> 模块：URI 身份（`uri` / `uri_literal` / `uno` / `kind` / `errc`）
>
> 设计见 [uri-design.md](uri-design.md)；剩余工作见 [uri-todo.md](uri-todo.md)。
>
> 状态：已实现。精确文本解析、进程级 intern、32 位 uno（64 位计数器分配）、编译期字面量、`kind` 目录、错误分类与流输出均可用；注册表按 128 个分片组织，URI benchmark 可运行。

## 1. 文件与 target

| 文件 | 职责 |
| --- | --- |
| `src/cyberverse/resource/uri.hpp` | `uri` handle、`make_uri` / `must_make_uri`、字面量注册模板、`uri_registry_size`、`std::hash<uri>`、内联 `operator<<` |
| `src/cyberverse/resource/uri_literal.hpp` | `detail::fixed_string`、`uri_literal<Text>`、`_uri` 字面量 |
| `src/cyberverse/resource/types.hpp` | `uno = std::uint32_t` 与保留值 `no_uno` |
| `src/cyberverse/resource/kind.hpp` | kind 枚举、`all_kinds`、`kind_from_string`、`to_string`、内联 `operator<<` |
| `src/cyberverse/resource/error.hpp` / `error.cpp` | `errc`、`error_category()`、`make_error_code` |
| `src/cyberverse/resource/detail/uri_syntax.hpp` | 无分配的 constexpr 解析器，运行时和字面量共用 |
| `src/cyberverse/resource/detail/uri_parts.hpp` | 注册表内部不可变 URI 载荷；供 handle 内联 accessor 使用 |
| `src/cyberverse/resource/uri.cpp` | 分片注册表、文本索引和 uno 分配 |

全部编进核心 target `cyberverse::resource::static_lib`；identity 层不依赖 runtime、Boost 或其它 Cyberverse 模块。

## 2. 公共 API 行为

| API | 语义 |
| --- | --- |
| `make_uri(std::string_view) -> std::expected<uri, std::error_code>` | 解析、校验、注册；重复文本返回同一 handle；无效文本返回第一个错误；分配失败抛 `std::bad_alloc` |
| `must_make_uri(std::string_view) -> uri` | 同上，但失败抛 `std::system_error` |
| `make_uri(uri_literal<Text>) -> uri` | 使用编译期已完成校验的 kind/org/path，跳过运行时解析，仍执行注册；uno 耗尽抛 `std::system_error` |
| `uri_registry_size() noexcept -> std::size_t` | 当前 intern 条目数；分片汇总，条目不会回收，因此单调不减 |
| `operator<<(std::ostream&, uri)` | 写入精确 URI 文本；无效 handle 不写内容 |
| `uri::uno/is_valid/operator bool/kind/org/path/text/to_string/hash` | 只读身份查询；无效 handle 返回 `no_uno`/空/`kind::undefined` |
| `uri::operator==` | 按注册对象（parts 指针）比较；同一文本的重复注册相等，所有无效 handle 相等 |
| `std::hash<uri>` | 返回 `uri::uno()` |

`uri` 由 `const detail::uri_parts*` 与 `uno` 两个字段组成；在 64 位平台上为 16 字节，可平凡复制。默认构造的 handle 无效。

`kind` API：

- `kind` 枚举（连续编号）：`undefined = 0`、`shader_binding_layout = 1`；engine kind `shader_binding_layout`/`texture`/`cpu_buffer`/`gpu_buffer`（`cpu_buffer` 由 resource 定义；GPU-backed kinds 由 render-core 实现）；通用 kind `mesh`/`material`/`shader`/`audio`/`scene`/`animation`/`font`/`script`/`config`/`text`/`binary`；`graphics_pipeline` 和 `compute_pipeline` 追加在 `binary` 之后，用于区分两种 pipeline asset。旧名称 `pso` 仍不被接受；目录没有保留值间隙。
- `all_kinds`、`kind_count`、`is_valid(kind)`、`to_string(kind)`、`kind_from_string(std::string_view)`、`operator<<`。
- `kind_from_string` 精确匹配 lower-case 名；`"undefined"` 可解析但不被 URI 解析器接受。

`errc` API：`errc` 枚举、`error_category()`（名称 `"cyberverse resource"`）、`make_error_code(errc)`、`to_string(errc)`；通过 `std::is_error_code_enum` 参与隐式转换。

## 3. 注册表实现

注册表是函数内静态对象，进程生命周期内存在：

```
uri_registry
 ├── shard[0]      alignas(64) shared_mutex + deque<uri_parts> + unordered_map<registration_key, uri_parts*>
 ├── ...
 ├── shard[127]
 └── atomic<uint64_t> next_uno_
```

- `k_shard_count == 128`，2 的幂，用文本 hash 的低位掩码选片。
- `uri_registry_shard` 使用 `alignas(64)`，避免相邻分片的 mutex、map、deque 状态互相 false sharing。
- 每个分片独立加锁；不同分片上的锁互不阻塞，写路径仍共享一个原子 uno 计数器。
- `parts` 是 `std::deque<detail::uri_parts>`：插入不移动已有元素，`uri` 保存的指针在进程内始终有效。deque 声明在 index 之前，使 index（key 指向 deque 文本）先析构。
- `index` 是 `unordered_map<registration_key, uri_parts*>`；`registration_key` 携带 `string_view` 与预计算 hash，hasher 直接返回该 hash，避免对同一文本二次计算；相等比较先比 hash 再比完整文本。
- 相同文本必然路由到同一分片，因此 dedup、`operator==`（指针相等）和 handle 身份都不受影响。hash 只用于选片和索引加速，最终身份由完整文本比较决定；hash 碰撞不会合并不同文本。
- 无 erase/freeze/compaction；没有公开的 registry API。

`detail::uri_parts`：

```cpp
struct uri_parts {
  resource::kind kind;
  std::string text;
  std::string org;
  std::string path;
  uno id = no_uno;
};
```

定义在 `detail/uri_parts.hpp`，由 `uri.hpp` 与注册表实现共享，以便简单 handle accessor 可以内联。

## 4. 注册路径

`uri_registry::regist(kind, text, org, path)`：

1. 计算一次 `std::hash<std::string_view>`，选分片，构造 `registration_key{text, hash}`。
2. 取分片 `shared_lock` 查索引；命中直接返回已有 parts。
3. 释放 shared lock，取同一分片 `unique_lock`。
4. 持 unique lock 再查一次：另一个线程可能已完成插入，直接返回其 parts。
5. `next_uno_.fetch_add(1, relaxed)` 预留 id；`id >= no_uno` 返回 `too_many_uris`。
6. 把 `uri_parts` 追加到该分片 deque；deque 地址稳定。
7. 向索引 `emplace`；如果插入抛异常，回滚 guard 移除刚追加的 deque 元素。
8. 返回 parts 指针；`uri` 构造为 `uri{parts, parts->id}`。

`make_uri` 先调用 `detail::parse_uri_syntax`（无分配），失败直接返回 error；解析成功后把原始文本、org、path 交给注册表，注册表复制成 owning string。

`make_uri(uri_literal<Text>)` 走 `detail::make_uri_from_parts`：同样调用 `regist`，但跳过解析。字面量文本、kind、org、path 均来自编译期。

## 5. uno 分配与身份

- `uno = std::uint32_t`，`no_uno = UINT32_MAX`，`no_uno` 永不分配给真实 URI。
- 分配源是 `std::atomic<std::uint64_t> next_uno_`；64 位计数器保证在 32 位 uno 空间耗尽之前不会回绕，之后所有预留都返回 `>= no_uno` 并失败。
- 正常情况下 id 从 0 开始紧凑递增；并发下分配顺序由原子操作决定，不保证与线程可观察的注册顺序一致；失败注册可能留下空洞。
- `uri::uno()` 是 handle 中保存的 id；`uri::hash()` 和 `std::hash<uri>` 都直接使用它。
- `uri` 不是数组下标，id 不保证连续；不能假设 `uri_registry_size() == max(uno) + 1`。
- `uri_registry_size()` 逐分片取 shared lock 累加 `parts.size()`；并发调用可能观察到不同分片的组合，而不是全局瞬时快照；条目从不回收，因此计数单调不减。

## 6. 编译期字面量实现

- `detail::fixed_string<N>` 以 `char[N]` 作为 NTTP；`view()` 去掉结尾 null。
- `uri_literal<Text>` 在类内定义 `static constexpr auto parsed = parse_uri_syntax(Text.view())`，并用 `static_assert(parsed.has_value())` 拒绝非法文本；`kind()/org()/path()/text()` 返回解析结果。
- `"..."_uri` 是 `operator""_uri` 模板，返回 `uri_literal<Text>`；与显式 `uri_literal<"..."` 同一类型。
- `test/uri_literal_invalid.cpp` 是编译失败测试：CTest 的 `uri_literal_compile_fail` 期望编译失败。

## 7. 并发与生命周期

| 对象/路径 | 同步方式 | 说明 |
| --- | --- | --- |
| `uri` handle 复制、比较、accessor | 无锁 | handle 是值类型；指向的 `uri_parts` 构造后不可变 |
| `shard.index` / `shard.parts` 读 | 分片 `shared_lock` | `find_in_shard` 不加锁，调用方必须持锁 |
| 新文本注册 | 分片 `unique_lock` | 同分片写串行；不同分片并行 |
| 同一文本并发注册 | 分片 unique + recheck | 一个线程插入，其他线程返回同一 parts，不产生重复条目 |
| `next_uno_` | `atomic<uint64_t>` relaxed fetch_add | 写路径唯一的全局共享状态；读路径不访问 |
| `uri_registry_size()` | 逐分片 `shared_lock` | 汇总计数，不是跨分片瞬时快照 |
| 注册表生命周期 | 函数内 static | 进程级；没有 freeze/erase |

并发测试覆盖：同一文本多线程 dedup、不同文本并发注册（唯一 uno、同一 handle、size 增量精确）、并发读写混合。TSan 为手工运行、未固化为 CI（见 [uri-todo.md](uri-todo.md)）。

## 8. 测试

`test/uri_test.cpp`（14 个用例，其中 3 个 `[thread]`）：

- 解析字段、同一文本 dedup、全部合法 kind、非法文本拒绝、默认 handle、错误 category/message；
- `unordered_map<uri>` key、`must_make_uri` 抛错、字面量编译期校验、ostream 输出；
- 并发注册同一文本、跨分片并发注册不同文本、并发读+写、`uri_registry_size` 增量。

`test/kind_test.cpp`（6 个用例）：kind 名往返、`is_valid`、精确匹配、`undefined` 工具解析、未知名拒绝、ostream 输出。

另有 `test/uri_literal_invalid.cpp`（编译失败 CTest）与 RTTI-free probe 对 umbrella 的编译覆盖。

## 9. Benchmark

`benchmark/uri_benchmark.cpp`（`cyberverse_resource_benchmarks`，Google Benchmark，Release）覆盖：

- 单线程读：accessor、`to_string`、已注册文本 `make_uri`、`unordered_map<uri, ...>` 查找；
- 单线程写：从未注册文本的 `must_make_uri`；
- 多线程（`ThreadRange(1, 8)`）：accessor、注册表文本查找、uri-keyed map 查找、新文本注册、混合读写。

写 benchmark 固定 `->Iterations(2048)`：注册表不释放条目，每次计时的迭代必须使用预生成的、从未注册的文本，否则会退化为读路径。

参考测量（Apple M3 Pro，12 核，Release，5 次重复中位数；数值是当时记录，不是当前机器的保证）：

| 场景 | 单锁实现 | 分片实现 |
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

解释：单把全局 `shared_mutex` 在并发写时出现 convoy；分成 128 片后不同文本的注册/查找不再经过同一把锁，写路径只剩一个原子计数器。分片数在 32/64/128/256 之间实测后选 128：32 的写争用仍明显，256 的全量扫描 locality 更差。全量 accessor 的并发吞吐略有下降，是因为 `uri_parts` 分散在 128 个 deque 中，locality 变差；读路径本身没有额外加锁。

## 10. 已知限制

- `errc::out_of_memory` 已保留但不会被产生；分配失败直接抛 `std::bad_alloc`。
- 没有布局/平凡复制的编译期守卫；16 字节是文档承诺，需测试固定（见 TODO）。
- `uri_registry_size()` 不是全局瞬时快照；若上层需要严格快照，需要额外设计。
- 注册表条目永不回收；长生命周期进程的 URI 内存只增不减。
- 无 freeze/erase/compaction；注册表析构期间不保证其它线程仍在调用 URI API（与普通静态对象一致）。
- 同一文本的热点注册仍串行到单个分片；热点读取共享该分片的 read lock。
