# URI 身份层 TODO

> 模块：URI 身份（`uri` / `uri_literal` / `uno` / `kind` / `errc`）
>
> 设计见 [uri-design.md](uri-design.md)；实现现状见 [uri-module.md](uri-module.md)。
>
> 优先级：**P0** 补足契约/可观测性；**P1** 需 benchmark 驱动；**P2** 设计评审或明确不做。
> 已完成项不在此列出；实现某功能时同步删除本文件对应条目并更新 [uri-module.md](uri-module.md)。

## P0：契约与可观测性

### U1 布局与平凡复制守卫

- **现状**：`uri` 是 pointer + uno 两字设计，文档承诺 64 位平台 16 字节，但没有测试固定。
- **要做**：在 `test/uri_test.cpp` 增加 `static_assert(sizeof(uri) == 2 * sizeof(void*))`（或平台条件表达式）与 `std::is_trivially_copyable_v<uri>`；若未来字段变化，必须显式修改文档承诺。
- **验收**：布局断言在 64 位构建上编译通过；文档与测试一致。

### U2 字面量路径 benchmark

- **现状**：写 benchmark 只覆盖 `must_make_uri`；`make_uri(uri_literal)` 跳过解析的收益没有量化。
- **要做**：增加固定字面量的注册/查找 benchmark，与运行时文本路径对比；注意字面量路径仍是注册操作，第一次必然写入。
- **验收**：Release 下可重复测量；结果记录在 [uri-module.md](uri-module.md) 的 benchmark 表。

### U3 热文本争用 benchmark

- **现状**：现有写 benchmark 使用不同文本，测的是分片并行度；没有测同一文本的热点争用。
- **要做**：增加“所有线程反复注册/查询同一文本”的 workload，量化单分片 read/write lock 的争用。
- **验收**：给出 1/2/4/8 线程数据；若争用明显，再评估线程本地缓存或读路径优化。

### U4 sanitizer 固化

- **现状**：`[uri][thread]` 的 TSan 运行是手工命令，未进入 CI/脚本；ASan/UBSan 覆盖常规测试。
- **要做**：把 TSan 运行加入开发脚本或 CI；记录平台/编译器版本。
- **验收**：一条命令可复现；失败会阻断合并。

### U5 `errc::out_of_memory` 决策

- **现状**：枚举保留，但分配失败直接传播 `std::bad_alloc`，该错误码永远不会产生。
- **要做**：三选一——(a) 保留为预留值并在文档明确；(b) 把分配失败映射到该错误码；(c) 删除枚举（需接受 API/枚举值变更成本）。枚举值必须保持稳定，不能重排。
- **验收**：`errc` 的文档、测试和实现一致；不出现“声明了但永不产生且无说明”的枚举。

## P1：性能与架构（需 benchmark 驱动）

### U6 恢复全量扫描 locality

- **现状**：`uri_parts` 分散在 128 个分片 deque 中，8 线程全量 accessor 吞吐比单 arena 略低。
- **要做**：评估把 `uri_parts` 放回单一 append-only arena，仅 index/lock 分片；写入仍可并行，但 arena 的分配权和失败回滚策略需要设计（能否接受孤儿条目）。目标是把 8 线程 accessor 恢复到约 1.9 G/s 量级。
- **验收**：benchmark 证明收益；失败注册不产生可见条目；TSan/ASan 通过。

### U7 lock-free 读路径

- **现状**：读路径取分片 `shared_mutex`；热点文本仍可能受读者锁开销限制。
- **要做**：评估每分片 atomic open-addressing 表 + writer mutex 替代 `shared_mutex`；需要 resize、旧表回收（hazard/epoch）和 TSan 证明。只有分片后读写仍被锁限制时才推进。
- **验收**：读吞吐提升且身份/dedup 语义不变；并发安全有测试。

### U8 分片数平台化验证

- **现状**：`k_shard_count = 128` 是 Darwin/8 线程实测值。
- **要做**：在 16/32 线程、Linux/Windows 和真实加载 profile 上复测，决定保持固定常量还是引入受控配置。
- **验收**：不同平台的数据与结论记录在案；若改为可配置，默认值保持当前行为。

### U9 `std::shared_mutex` 跨平台行为

- **要做**：验证 Linux/Windows 的读者/写者公平性与写路径性能；当前分片数和锁选择以 Darwin 实测为依据。
- **验收**：给出平台对比；若需要不同分片策略，先更新 [uri-design.md](uri-design.md)。

### U10 `uri_registry_size()` 一致性

- **现状**：逐分片汇总，不是全局瞬时快照。
- **要做**：确认上层是否真的需要严格快照；若需要，设计额外的全局版本/计数器，同时避免给写路径增加原子争用。
- **验收**：需求有明确使用点；实现不破坏无锁读路径。

### U11 热点 URI 缓存策略

- **要做**：如果真实 workload 反复查询少数 URI，评估线程本地缓存或更细的读路径；任何方案必须保持同一文本 → 同一 parts 指针和 dedup 语义。
- **验收**：benchmark 有收益；缓存失效/生命周期不引入悬空 handle。

### U12 `too_many_uris` 边界验证

- **现状**：2^32 个 URI 无法在测试中实际耗尽。
- **要做**：通过内部测试 seam 验证，或在文档中明确该边界不可达/不测试；不建议为测试引入公开 API。
- **验收**：决策落地；文档不再留下未解释的边界。

## P2：需要设计评审、当前明确不做

### U13 注册表 erase / freeze / compaction

- **现状**：process-lifetime，不提供公开回收 API。
- **要做**：若长生命周期编辑器需要释放内存，必须先修改 [uri-design.md](uri-design.md) 与 `resource/AGENTS.md` 的设计约束并单独评审；不能直接把 API 加到 URI 层。
- **验收**：有评审结论；未评审前不实现。

### U14 大小写折叠、legacy alias、Unicode、percent-decoding

- **现状**：精确语法是有意设计。
- **要做**：只有产品明确要求时才改，且必须保持已有合法文本的身份不变；需要迁移/兼容方案。
- **验收**：设计评审 + 迁移测试。

### U15 RTTI / `void*` / raw parts 访问

- **现状**：`uri` 和内部 parts 不提供 raw 访问；RTTI-free probe 保留。
- **要做**：维持现状；任何 raw 访问提案需说明 ABI/生命周期/类型安全影响。
- **验收**：probe 继续通过。

### U16 `const uri&` 参数

- **现状**：按值传递；仅复制构造/赋值和按引用暴露元素的视图/迭代器例外。
- **要做**：维持现状；新增 API 审查时拒绝无意义的 `const uri&`。
- **验收**：`resource/AGENTS.md` 与代码一致。

### U17 把加载/lease/manager 语义下沉到 URI 层

- **现状**：URI 只做身份。
- **要做**：维持边界；资源加载和生命周期属于 [asset-design.md](asset-design.md)、[load-design.md](load-design.md)、[manager-design.md](manager-design.md)。
- **验收**：URI 层不出现 manager/slot/lease 依赖。

## 维护清单

修改 URI 层时同步检查：

1. [uri-design.md](uri-design.md)：语法、kind、错误模型、并发/生命周期约束。
2. [uri-module.md](uri-module.md)：公共 API、注册路径、uno、分片数、benchmark 数据。
3. `resource/AGENTS.md`：注册表锁定策略、uno 语义、“不暴露 lookup/erase/freeze”约束。
4. `README.md`：公共 API、`uno` 语义、benchmark 入口。
5. 工作区根 `CLAUDE.md` 的 resource 小节：引擎级 URI 事实。
6. `test/uri_test.cpp` / `test/kind_test.cpp`：语法、拒绝路径、literal、并发、尺寸/生命周期契约。
7. `benchmark/uri_benchmark.cpp`：读写、并发和布局相关性能变化。
