# Deterministic Sync Sandbox

This article describes the single-process deterministic sync cluster sandbox under `tests/common/data/sync/sandbox/` and the cluster cases under `tests/common/data/sync/cluster/`. The sandbox creates N real `SyncRuntime` nodes inside one test process while replacing time, randomness, networking, and executors with injectable implementations, so failures and convergence can be replayed deterministically in virtual time.

## 1. Architecture

The sandbox does not simulate the protocol: nodes execute the real production sync code.

- Each node is an independent `SyncRuntime` instance with its own data directory, SQLite files, `IdentityStore`, `SyncSourceRegistry`, and log sink.
- Framing, handshakes, Ed25519 signatures, X25519 key exchange, and AEAD session encryption are all production implementations.
- Node dependencies are injected through `SyncNodeDeps`: virtual clock, deterministic random, sandbox executor, in-memory transport, and sandbox log sink.
- A single-threaded `SandboxScheduler` runs on the test thread, and all node work runs inside fibers.

Components:

| File | Responsibility |
| --- | --- |
| `SandboxFiber.{h,cpp}` | Stackful fibers: Fiber API on Windows, `ucontext` on POSIX, 128 KiB stacks |
| `SandboxScheduler.{h,cpp}` | Ready queue, unified event priority queue, virtual clock, task/event recording, strict mode, `runFor` |
| `SandboxClock.{h,cpp}` | `ISyncClock` implementation: `sleepUntil` blocks the current fiber, `wakeAll` wakes all sleepers |
| `SandboxRandom.{h,cpp}` | `ISyncRandom` implementation: xoshiro256** seeded by splitmix64, a single shared stream per sandbox |
| `SandboxExecutor.{h,cpp}` | `ISyncExecutor` implementation: every `postWorker`/`postIo`/timer callback becomes a fiber task |
| `SandboxNetwork.{h,cpp}` | Endpoint table, in-memory socket pairs, `SandboxSocket`/`SandboxTransport`, and fault policies |
| `SandboxLog.{h,cpp}` | `ISyncLogSink` implementation collecting logs per node |
| `Sandbox.{h,cpp}` | Test-facing cluster facade: node creation, start/stop, multi-dataset write/read, convergence, event hash |
| `SandboxRecorder.{h,cpp}` | Records operation sequences and emits replayable C++ test scripts |
| `SandboxSupport.h` | Fixed secret, dataset constant, node config builder, temp directory prefix |

Node configuration defaults to: `enabled = true`, `nodeId = 1..N`, a fixed 64-character hex PSK, a `nodes` list containing all nodes, `datasets = {"data:test"}` (extendable through `SandboxOptions::datasets`), `bindAddress = "127.0.0.1"`, and ports derived from a per-sandbox base port plus node id. Each node directory contains one SQLite file per dataset, `sync/identity.db`, `sync/node_identity.key`, and `sync/trusted_nodes.json`. Identities are generated through `SandboxRandom` and written to disk during sandbox setup; restarting a node reuses the same files.

Production behavior is unchanged: the default `SyncRuntime()` uses `defaultSyncNodeDeps()` with the real clock, real libsodium random, real asio executor and transport. `SyncRuntime::getInstance()` remains available for `DatabaseSyncDriver` and existing tests.

## 2. Scheduling and Determinism

The sandbox uses one test thread and one stackful fiber per task, without OS threads per node:

1. The ready queue is ordered by monotonically increasing `wakeSequence`, FIFO. One fiber is resumed at a time and runs until it blocks or finishes.
2. Every blocking point blocks the current fiber and yields to the scheduler; all time-dependent waits use the virtual clock.
3. When the ready queue is empty, virtual time advances to the next event. Timers, message delivery, and sleep expirations share one priority queue ordered by `(timeMs, sequence)`.
4. `runFor(ms)` returns when virtual time reaches the target or no pending work remains; it never reads a real clock or calls `sleep_for`.
5. All randomness comes from the single `SandboxRandom` stream, and the scheduler fixes the order in which random values are consumed.
6. Strict mode (enabled by default): calling `SandboxClock`, `SandboxSocket`, `SandboxExecutor`, or `SandboxRandom` outside a scheduled task fails the test immediately, catching missed blocking points or real-time dependencies.
7. A single `runFor` has a 5,000,000 operation limit; exceeding it reports an error instead of hanging.

The event recorder stores `(timeMs, nodeId, eventType, key)` for node lifecycle, data writes, network send/drop/duplicate/reorder/dial/reset, and related state changes. `Sandbox::eventLogHash()` computes an FNV-1a 64-bit hash over these events; the same seed and operation sequence must produce the same hash.

## 3. In-Memory Network and Fault Model

`SandboxNetwork` keeps a listener table keyed by `(address, port)`, uses `127.0.0.1` as `bindAddress`, and allocates ports from 25000 upward per sandbox instance. A matching `dial` creates a pair of `SandboxSocket` instances. Each direction has an independent `deque<Chunk>`: `writeSome` accepts all bytes and creates a chunk with `readyAtMs`; `readSome` only consumes the head when `readyAtMs <= now`. It returns `0` for would-block and `-1` for closed. `close` marks the peer as closed, and the peer reads `-1` after draining arrived bytes.

Fault APIs are exposed through `sandbox.network()`:

| API | Semantics |
| --- | --- |
| `setLatency(ms)` | Adds delivery latency to data chunks and connection callbacks |
| `setDropRate(p)` | Drops written chunks probabilistically while the writer still reports success |
| `setDuplicateRate(p)` | Enqueues a second copy of a chunk probabilistically |
| `setReorderRate(p)` | Pushes a chunk's `readyAtMs` back by a random delay probabilistically |
| `partition({A}, {B})` | Drops cross-partition delivery in both directions without closing links |
| `heal()` | Removes partition rules |
| `blackhole(node, enabled)` | Drops all traffic to and from a node |
| `halfOpen(node, enabled)` | Keeps links open while dropping traffic in both directions |
| `setDialFailureDelayMs(ms)` | Delays dial failure callbacks to simulate connect timeouts |
| `setMaxWriteChunk(bytes)` | Caps bytes accepted by a single `writeSome`, exercising fragmented writes |
| `setMaxBufferedBytes(bytes)` | Caps unread peer buffer; returns `0` (would-block) when full |
| `corruptOnce(from, to, offset, mask, skip)` | Flips a byte in the next (or after `skip`) write in a direction; negative offset counts from the end |
| `delayNextWrite(from, to, delayMs, skip)` | Delays delivery of the next (or `skip`-th) write in a direction, useful for handshake timeouts |
| `captureFrameOnce(from, to, callback)` | Captures the next complete wire frame (4-byte length prefix + body) in a direction |
| `injectFrame(from, to, bytes, delayMs)` | Injects raw bytes in a direction; queues until the next connection if none is active |
| `truncateNextWrite(from, to, bytes)` | Accepts the given bytes then closes the link, simulating a half-written frame |
| `swapIdentity(a, b)` | Swaps identity files of two sandbox nodes via the handler registered by `Sandbox` |
| `resetLink(a, b)` | Explicitly breaks a pair of nodes and closes both sockets |
| `resetAllLinks()` | Breaks all active in-memory links |

Partitions do not tear links down automatically; production timeouts, retries, vector exchange, and snapshot repair drive recovery. Use `resetLink` when a test needs an explicit socket break.

## 4. Writing New Cases

Cluster cases live in `tests/common/data/sync/cluster/`, with the suite name matching the file name:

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

Facade highlights:

- `start()` / `startNode(id)` / `stopNode(id)` / `restartNode(id)`: start all nodes, join a single node, stop or restart in place; data directories and identity files are preserved.
- `runFor(ms)`: advances virtual time and runs scheduled work until the target time or no pending work remains.
- `waitConverged(maxMs)`: advances in virtual slices until all nodes have identical data and applied vectors.
- `upsert(id, table, key, field, value)` / `read(id, table, key, field)`: local write/read through the node's own `BlockStore`, table schema, and capture path; the table schema is ensured on all nodes.
- `upsertIn(id, dataset, table, key, field, value)` / `readIn(...)`: multi-dataset variants.
- `trimJournal(id, dataset, origin, upTo)`: trims journal entries and advances the floor to trigger snapshot scenarios.
- `runtime(id)`: direct access to a node's `SyncRuntime`, for table policies, metrics, or diagnostics.
- `nodeDir(id)` / `port(id)`: node data directory and listening port, for trust-store setup or raw test-side connections.
- `messageCount()`: number of recorded `net.send` events, used for message-budget assertions in scale cases.
- `eventLogHash()`: event hash for deterministic replay assertions.
- `configureNodes`: callback in `SandboxOptions` to adjust each node's `SyncConfig` (snapshot throttling, election timings, table policies, and so on).

`SandboxRecorder` records facade operations and emits a paste-ready C++ replay script:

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

`SandboxRecorderTest.RandomizedWorkloadsConvergeWithoutForkAcrossFiftySeeds` uses a deterministic randomized operation generator over 50 seeds with mixed writes, time advances, node restarts, and faults, asserting convergence and identical node data; failures print the replay script for that seed.

Scale cases run as a node-count matrix named with `Slow` (such as `TenNodesSlowConvergeWithinBudget`, `TwentyNodesSlowConvergeWithinBudget`, and `ThirtyNodesSlowConvergeWithinBudget`) and assert virtual-time and `net.send` message budgets for connection and write phases. They run by default; skip the slow group locally with `--gtest_filter=-*Slow*` when needed.

Deterministic fuzzing for protocol and frame paths lives in `tests/common/data/sync/SyncFuzzTest.cpp`, covering mutation of handshake, `SyncMessage`, change-set and table-schema, batch-envelope and pack codecs, `SecureSession` rejection of tampered, truncated and replayed frames, and snapshot manifest signature plus Merkle proof verification.

Notes:

- Helper functions and types in test files must use globally unique names (prefer a test-file or `sandbox_*` prefix); do not rely on anonymous namespaces because `c++.unity_build` merges translation units.
- Do not call sandbox clocks, random, sockets, or executors directly from the test thread. Access node state through the `Sandbox` facade or `scheduler().runInline(nodeId, fn)`.
- Writes and reads execute SQLite synchronously on the single test thread. Avoid real blocking waits inside fibers; advance virtual time with `runFor`.
- Keep virtual-time budgets bounded; large cluster cases should use a `DISABLED_` or `Slow` identifier so they stay out of the default suite.

## 5. Limitations

- Single process and single test thread only; no multi-process nodes, standalone node binaries, or new xmake targets.
- SQLite and filesystem operations run synchronously inside a task; the scheduler cannot preempt mid-call. Determinism relies on production sync code keeping all waits behind the injected interfaces.
- Inbound snapshot state and some in-memory sessions are not persisted; restarting a node discards unfinished inbound snapshot sessions and renegotiates them, while committed business data, journals, and identities remain on disk.
- Production asio thread counts are chosen by `defaultSyncNodeDeps()` and the asio executor backend; the sandbox itself starts no extra threads.
- Strict mode rejects calls to sandbox clock, random, sockets, or executor from outside scheduled tasks; test-side operations must go through the `Sandbox` facade.
