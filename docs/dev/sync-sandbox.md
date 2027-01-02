# 同步确定性沙箱

本文介绍 `tests/common/data/sync/sandbox/` 中的单进程确定性同步集群沙箱，以及 `tests/common/data/sync/cluster/` 下的集群用例。沙箱用于在单个测试进程里构造 N 个真实的 `SyncRuntime` 节点，同时把时间、随机、网络与执行器从生产实现中剥离出来，使测试可以在虚拟时间内确定性重放故障与收敛过程。

## 1. 架构

沙箱不是模拟协议实现，节点仍然运行真实的生产同步代码：

- 每个节点是一个独立的 `SyncRuntime` 实例，拥有独立的数据目录、SQLite 文件、`IdentityStore`、`SyncSourceRegistry` 与日志出口。
- 传输层使用真实帧编解码、握手、Ed25519 签名、X25519 密钥交换与 AEAD 会话加密。
- 节点依赖通过 `SyncNodeDeps` 注入：虚拟时钟、确定性随机、沙箱执行器、内存传输与沙箱日志。
- 单线程调度器 `SandboxScheduler` 运行在测试线程上，所有节点逻辑都在 fiber 中执行。

主要组件：

| 文件 | 职责 |
| --- | --- |
| `SandboxFiber.{h,cpp}` | 有栈 fiber：Windows 使用 Fiber API，POSIX 使用 `ucontext`，栈大小 128 KiB |
| `SandboxScheduler.{h,cpp}` | 就绪队列、统一事件优先队列、虚拟时钟、任务与事件记录、严格模式、`runFor` |
| `SandboxClock.{h,cpp}` | 实现 `ISyncClock`，`sleepUntil` 阻塞当前 fiber，`wakeAll` 唤醒全部 sleeper |
| `SandboxRandom.{h,cpp}` | 实现 `ISyncRandom`，xoshiro256** + splitmix64 播种，全沙箱共用一条随机流 |
| `SandboxExecutor.{h,cpp}` | 实现 `ISyncExecutor`，每次 `postWorker`/`postIo`/定时器回调生成一个 fiber 任务 |
| `SandboxNetwork.{h,cpp}` | 端口监听表、内存连接对、`SandboxSocket`/`SandboxTransport` 与故障策略 |
| `SandboxLog.{h,cpp}` | 实现 `ISyncLogSink`，按节点分桶收集日志 |
| `Sandbox.{h,cpp}` | 面向测试的集群门面：节点创建、启停、多数据集写入读取、收敛判定、事件哈希 |
| `SandboxRecorder.{h,cpp}` | 记录操作序列并输出可重放的 C++ 用例脚本 |
| `SandboxSupport.h` | 固定密钥、数据集常量、节点配置生成、临时目录前缀 |

节点配置默认固定为：`enabled = true`、`nodeId = 1..N`、固定 64 位十六进制 PSK、`nodes` 列出全部节点、`datasets = {"data:test"}`（可通过 `SandboxOptions::datasets` 扩展为多数据集）、`bindAddress = "127.0.0.1"`、端口为沙箱实例分配的基础端口加节点号。每个节点目录包含各数据集的 SQLite 文件、`sync/identity.db`、`sync/node_identity.key` 与 `sync/trusted_nodes.json`。身份在沙箱启动阶段通过 `SandboxRandom` 生成并落盘，重启节点复用同一文件。

生产路径不变：默认 `SyncRuntime()` 使用 `defaultSyncNodeDeps()`，仍是真实时钟、真实 libsodium 随机、真实 asio 执行器与传输。`SyncRuntime::getInstance()` 保留，`DatabaseSyncDriver` 与既有测试仍走默认实例。

## 2. 调度与确定性规则

沙箱采用单测试线程 + 每任务一个有栈 fiber，不使用 OS 线程模拟节点：

1. 就绪队列按 `wakeSequence` 升序 FIFO 出队；每次放行一个 fiber，运行到它主动阻塞或结束。
2. 当前 fiber 调用任意阻塞点后进入阻塞并让出；沙箱内所有时间相关等待都落到虚拟时钟。
3. 就绪队列为空时，虚拟时钟推进到下一个事件时间；定时器、消息投递、sleep 到期共用按 `(timeMs, sequence)` 排序的优先队列。
4. `runFor(ms)` 在虚拟时钟到达目标或没有待处理项时返回，不读取真实时钟、不调用 `sleep_for`。
5. 沙箱内所有随机都来自同一个 `SandboxRandom` 流，事件顺序与随机消耗顺序由调度器固定。
6. 严格模式（默认开启）：`SandboxClock`、`SandboxSocket`、`SandboxExecutor`、`SandboxRandom` 在非调度任务上下文调用时直接判定测试失败，用于抓出漏掉的阻塞点或真实时间依赖。
7. 单次 `runFor` 的操作数设有 5,000,000 上限，超限立即报错而不是卡死。

事件记录器按 `(timeMs, nodeId, eventType, key)` 记录节点启停、数据写入、网络收发/丢包/重复/乱序/拨号/重置等状态变化；`Sandbox::eventLogHash()` 对这些事件做 FNV-1a 64 位哈希，相同 seed 与操作序列必须得到相同哈希。

## 3. 内存网络与故障模型

`SandboxNetwork` 以 `(address, port)` 维护监听端点，`bindAddress` 统一为 `127.0.0.1`，端口从 25000 起按沙箱实例递增分配。`dial` 匹配端点时创建一对 `SandboxSocket`，每个方向维护独立的 `deque<Chunk>`：`writeSome` 接收全部字节并生成带 `readyAtMs` 的 chunk，`readSome` 只读取 `readyAtMs <= now` 的队首字节；无数据返回 `0`（would-block），关闭返回 `-1`。`close` 将对端标记为关闭，对端排空已到达数据后读到 `-1`。

故障 API 通过 `sandbox.network()` 使用：

| API | 语义 |
| --- | --- |
| `setLatency(ms)` | 为数据 chunk 与连接回调增加投递延迟 |
| `setDropRate(p)` | 按概率丢弃写入的 chunk，写入方仍返回成功 |
| `setDuplicateRate(p)` | 按概率把同一 chunk 入队两份 |
| `setReorderRate(p)` | 按概率把 chunk 的 `readyAtMs` 推后随机毫秒 |
| `partition({A}, {B})` | 双向丢弃跨分区投递，不主动拆链 |
| `heal()` | 清除分区规则 |
| `blackhole(node, enabled)` | 丢弃该节点全部收发数据 |
| `halfOpen(node, enabled)` | 保留链路但双向丢弃数据，不立即断链 |
| `setDialFailureDelayMs(ms)` | 拨号失败回调的延迟，用于模拟连接超时 |
| `setMaxWriteChunk(bytes)` | 限制单次 `writeSome` 接收字节数，构造真实分片写入 |
| `setMaxBufferedBytes(bytes)` | 限制对端未读缓冲，缓冲满时 `writeSome` 返回 `0`（would-block） |
| `corruptOnce(from, to, offset, mask, skip)` | 在下一次（或跳过 `skip` 次后的）指定方向写入中翻转指定字节；负 offset 从末尾计算 |
| `delayNextWrite(from, to, delayMs, skip)` | 延迟指定方向下一次（或第 `skip` 次）写入的投递时间，用于握手超时 |
| `captureFrameOnce(from, to, callback)` | 捕获指定方向下一个完整线上帧（4 字节长度前缀 + body） |
| `injectFrame(from, to, bytes, delayMs)` | 向指定方向注入原始字节流；无活动连接时排队到下一条连接建立 |
| `truncateNextWrite(from, to, bytes)` | 接收指定字节后断开该方向连接，模拟写一半断链 |
| `swapIdentity(a, b)` | 交换两个沙箱节点的身份文件（由 `Sandbox` 注册的交换处理器执行） |
| `resetLink(a, b)` | 显式断开两节点之间的连接并关闭两端 socket |
| `resetAllLinks()` | 断开当前全部内存连接 |

分区不会自动拆链，重连与修复由生产代码的超时、重试、向量交换与快照路径驱动；需要模拟物理断链时使用 `resetLink`。

## 4. 编写新用例

集群用例放在 `tests/common/data/sync/cluster/`，测试套件名与文件名一致：

```cpp
#include <gtest/gtest.h>

#include "common/data/sync/sandbox/Sandbox.h"

TEST(ExampleTest, WritesPropagate) {
    loic::test::SandboxOptions options;
    options.nodeCount = 3;
    options.seed = 1;
    options.strict = true;
    loic::test::Sandbox sandbox(options);

    sandbox.start();
    sandbox.runFor(2000);
    sandbox.upsert(1, "items", "row-1", "name", "hello");
    ASSERT_TRUE(sandbox.waitConverged(30000));
    auto value = sandbox.read(2, "items", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "hello");
}
```

常用门面：

- `start()` / `startNode(id)` / `stopNode(id)` / `restartNode(id)`：启动全部节点、单节点加入、停止与原地重启；数据目录与身份文件保留。
- `runFor(ms)`：推进虚拟时间并调度所有任务，直到到达目标时间或无待处理项。
- `waitConverged(maxMs)`：按虚拟时间片推进，直到所有节点数据与已应用向量一致。
- `upsert(id, table, key, field, value)` / `read(id, table, key, field)`：通过节点自己的 `BlockStore`、表 schema 与捕获路径执行本地写入与读取；表 schema 会在所有节点上同步创建。
- `upsertIn(id, dataset, table, key, field, value)` / `readIn(...)`：多数据集版本的写入与读取。
- `trimJournal(id, dataset, origin, upTo)`：裁剪指定节点数据集日志并推进 floor，用于触发快照场景。
- `runtime(id)`：直接访问节点 `SyncRuntime`，用于设置表策略、读取指标或检查诊断信息。
- `nodeDir(id)` / `port(id)`：获取节点数据目录与监听端口，用于准备 trust store 或构造测试侧原始连接。
- `messageCount()`：统计已记录的 `net.send` 事件数，可用于规模用例的消息数预算断言。
- `eventLogHash()`：确定性重放断言用的事件哈希。
- `configureNodes`：在 `SandboxOptions` 中提供回调，可修改每个节点的 `SyncConfig`（例如快照限流、选举超时、表策略）。

`SandboxRecorder` 用于记录门面操作并生成可直接粘贴运行的 C++ 重放脚本：

```cpp
loic::test::SandboxOptions options;
options.nodeCount = 3;
options.seed = 5001;
loic::test::SandboxRecorder recorder(options);
recorder.start();
recorder.runFor(1500);
recorder.upsert(1, "items", "row-1", "name", "hello");
recorder.setLatency(10);
recorder.heal();
bool converged = recorder.sandbox().waitConverged(60000);
if (!converged)
    ADD_FAILURE() << recorder.replayScript();
```

`SandboxRecorderTest.RandomizedWorkloadsConvergeWithoutForkAcrossFiftySeeds` 使用确定性随机操作生成器在 50 个 seed 上混合写入、时序推进、节点启停与故障注入，最终断言收敛与各节点数据一致；失败时输出对应 seed 的重放脚本。

规模用例按节点数矩阵运行并以 `Slow` 命名（如 `TenNodesSlowConvergeWithinBudget`、`TwentyNodesSlowConvergeWithinBudget`、`ThirtyNodesSlowConvergeWithinBudget`），断言连接与写入阶段的虚拟时间上限和 `net.send` 消息数上限。这些用例默认执行；如需在本地跳过慢速组，可使用 `--gtest_filter=-*Slow*`。

协议与帧路径的确定性模糊测试位于 `tests/common/data/sync/SyncFuzzTest.cpp`，覆盖握手、`SyncMessage`、变更集与表结构、批处理与 pack 的编解码变异，`SecureSession` 的篡改 / 截断 / 重放帧拒绝，以及快照 manifest 签名与 Merkle proof 校验。

注意事项：

- 测试辅助函数与类型需要使用全局唯一命名（推荐带测试文件或 `sandbox_*` 前缀），不要依赖匿名命名空间，以适配 `c++.unity_build` 的合并翻译单元。
- 不要在测试线程直接调用 `ISyncRuntime` 的虚拟时钟、随机、socket 或执行器；需要访问节点运行时状态时通过 `Sandbox` 门面或 `scheduler().runInline(nodeId, fn)`。
- 写入与读取都在锁内同步执行 SQLite；不要在 fiber 中执行真实阻塞等待，统一使用 `runFor` 推进虚拟时间。
- 新用例尽量控制虚拟时间预算；大规模节点用例应加 `DISABLED_` 或 `Slow` 标识，避免进入默认套件。

## 5. 限制

- 仅支持单进程单测试线程，不提供多进程节点、独立节点可执行文件或新增 xmake target。
- SQLite 与文件系统操作在任务内同步执行，调度器不会在 SQLite 调用中途抢占 fiber；确定性依赖生产代码不把真实阻塞等待带入同步 API。
- 节点快照入站状态与部分内存会话保存在内存中；节点重启会丢弃未完成的入站快照会话并重新协商，但已落盘的业务数据、日志与身份保留。
- 真实 asio 传输的线程数由生产 `defaultSyncNodeDeps()` 与 `AsioExecutor` 后端决定；沙箱本身不启动额外线程。
- 严格模式会拒绝在调度任务之外调用沙箱时钟、随机、socket 或执行器，测试侧必须通过 `Sandbox` 门面调用节点操作。
