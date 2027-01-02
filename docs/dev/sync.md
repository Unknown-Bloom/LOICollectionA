# 数据库多服同步

> [!NOTE]
> 本文描述 LOICollectionA 1.19.0 引入的数据库多服同步（`DatabaseSync`）。当前版本支持基于 `BlockStore` 的 SQLite 数据集，以及基于 `JsonStorage` 的四个 JSON 数据集（`json:cdk`、`json:notice`、`json:script`、`json:playerdata`）。

`DatabaseSync` 把多台服务器的数据库组织成一个**无中心写入、最终一致**的集群：每个节点都能本地直接读写，控制面通过完整 Raft 风格选主确定主服（负责心跳聚合、裁剪水位建议与可选玩家 Fence 协调），数据面按静态脊树泛洪经过批认证与 pack 加密的逻辑变更。核心由四部分组成：

- **控制面**：预投票（PreVote）、任期、随机选举超时、持久化 `term`/`votedFor`、多数派投票、心跳租约与法定人数确认、主服降级（完整 Raft 风格选主）；
- **数据面**：按 `NodeId` 静态构造 B 叉脊树，本地日志封成 Merkle 批并装入 `Pack` 沿树边受限泛洪，缺口按向量与 `RequestRange` 补齐；
- **快照与修复**：按 `origin` 的签名 `SnapshotManifest`、分页拉取与原子安装，周期性摘要比对发现同水位分歧，主服聚合水位驱动日志裁剪；
- **存储层**：混合逻辑时钟 + 单元格级 LWW + 删除墓碑 + 可选玩家写栅栏（CRDT 的最小集）。

## 1. 设计目标与边界

| 目标 | 实现方式 |
| --- | --- |
| 任意节点可写 | 本地事务直接提交，不等待选主或网络确认 |
| 网络分区后收敛 | 每节点独立记录变更日志，重连后按向量缺口补发 `FULL`/`PARTIAL` 批或按 origin 安装快照 |
| 30 节点规模可控 | 静态 B 叉脊树限制稳态连接数，批认证与 pack 加密降低密码学开销，固定 I/O 与 worker 线程 |
| 玩家切服一致性（可选） | `PlayerFence` 为主服协调的单调代次；`Quorum` 模式在多数派持久化并等待水位追平后才放行玩家写入 |
| 不复制物理 SQL | 只同步“表名 + 规范行键 + 列值”的逻辑行，本地重新物化为块模型与 side 表 |
| 跨服玩家身份一致 | 以正版 `xuid` 为规范身份，`uuid` 仅作本地映射 |
| 安全传输 | libsodium 密码套件：Ed25519 双向签名认证 + 临时 X25519 ECDHE 前向保密 + HKDF-SHA256（混合 PSK）+ XChaCha20-Poly1305 AEAD，首次连接公钥钉住（TOFU / Pinning）、防重放与自动密钥轮换 |
| 低侵入 | 业务模块继续使用 `TypedTable` / `TimeFold`，同步由存储层自动捕获 |

边界说明：

- `behaviorevent` 数据集不参与同步（事件日志数据量大且强本地性），配置中会被忽略并记录警告；
- JSON 数据集需使用 `json:` 前缀并显式加入 `Datasets`（不在默认列表中），不支持的 `json:*` 名称会被跳过并记录警告；
- 成员列表是**静态配置**：每个节点都在 `Nodes` 中列出全部成员（包含自己），不支持运行期动态扩缩容；
- 同步是异步、最终一致的：本地写入立即生效，其他节点在收到变更后收敛，不提供跨服线性一致读；
- **全量复制、不做分片**：每个数据集完整复制到集群，所有节点共享同一份逻辑数据；不提供按玩家或行的分片路由，玩家租约与推送覆盖整个数据集，避免无读路由时数据不可见；
- **快照由 origin 自己提供**：签名 manifest 只能由缺失 `origin` 的节点签发，页数据只从该节点连接获取；origin 永久离线时其名下历史单元格无法由其他节点代签恢复；
- **单协议栈**：当前仅使用握手 v3 与现有消息类型（`PreVote` 为 44/45 等）；`TreeUpdate`、`LeaseRequest`、`LeaseGrant`、`Redirect`、旧 `SnapshotRequest`/`SnapshotBegin`/`SnapshotChunk`/`SnapshotEnd` 仅保留枚举与优先级兼容，不再参与数据面流程；
- **玩家 Fence 默认关闭**：`BestEffort` 仅降低切服竞态，`Quorum` 才提供多数派封存与追平语义；具体边界见 3.8 节。

## 2. 架构总览

```txt
              控制面（完整 Raft 风格选主）              数据面（静态脊树 + Pack 泛洪）
   +----------------------------------------+   +------------------------------------+
   |  PreVote / 任期 / 持久化 votedFor       |   |  静态 B 叉树（根 = 最小 NodeId）     |
   |  多数派投票 / 心跳租约 / 法定人数确认    |   |    ├─ 子节点 A ── 孙节点 A1          |
   |  心跳水位聚合 / 裁剪建议 / 可选 Fence    |   |    └─ 子节点 B                      |
   +----------------------------------------+   +------------------------------------+
            主服与数据树根相互独立              本地写入 → 捕获日志 → Merkle 批 → Pack 泛洪
```

### 2.1 控制面：完整 Raft 风格选主

- 每个节点明确处于 `Follower`、`PreCandidate`、`Candidate` 或 `Leader` 角色；选举超时在 `ElectionTimeoutMinMs ~ ElectionTimeoutMaxMs` 之间随机取值。
- **持久化状态**：`term` 与 `votedFor` 在变更前通过原子写落盘到运行数据目录的 `election_state`（`SyncCrypto::writeFileAtomic`），节点重启后先恢复该状态再参与选举。状态文件缺失视为初始状态；文件损坏时记录错误并拒绝发起选举、授予预投票/选票与接受更高任期，不会静默重置为 0。
- **预投票（PreVote）**：`Follower`/`Candidate`/`PreCandidate` 超时后进入 `PreCandidate`，以 `term + 1` 作为预期任期向全部成员发送 `PreVoteRequest`（携带候选者日志新旧键 `{最近观察到的最大 HLC, 最大已应用/本地 seq}` 与已应用向量），不会修改本地 `term`/`votedFor`，也不落盘。投票者仅在自身不是 `Leader`、且最近 `ElectionTimeoutMinMs` 内没有收到合法 Leader 心跳，同时预期任期大于本地任期、候选者日志键不落后于本地时，才返回携带 `(预期任期, 候选者)` Ed25519 签名的 `PreVoteResponse`；预投票不记录候选者投票记忆。获得多数派预投票后，候选者才以该预期任期发起真实选举（单节点集群可直接进入正式选举并当选）。
- **正式投票**：`Candidate` 持久化 `{term, votedFor = self}` 并附带自投票证明、日志键与已应用向量发送 `VoteRequest`；投票者校验身份、`nodeId == sourceNode`、候选者自投票证明与日志新旧，收到更高任期时先持久化新任期并退回 `Follower`；同一任期仅投一票，授予前持久化 `{term, candidate}` 并重置选举截止时间，赞成票返回带 `(term, candidate)` 签名的 `VoteResponse`。候选者仅在 `Candidate` 角色统计同任期且签名合法的赞成票，集齐多数派后成为 `Leader`，并把全部 `VoteProof` 附在心跳中广播。
- **心跳与租约**：`Leader` 周期性广播带法定人数投票证明的 `Heartbeat`；接收方校验 Leader 身份与证明，更高任期先持久化再退回 `Follower` 并接受新主，同任期 `Leader` 忽略外来心跳。`Leader` 在心跳 ack 去重节点数加自身达到多数派后刷新 `lastQuorumAt`；若超过 `Election.LeaseTtlMs` 仍未确认多数派，则记录 `stepped down ... (quorum lost)` 并退回 `Follower`。`isLeader()`、`leaderKnown()`、`leaderId()` 与 Fence 处理等入口都会即时检查租约是否过期。
- 连接建立后双方交换 `Ready`、表结构与已应用向量；`Ready` 只做身份校验，不再改写任期或 Leader 信息，主服发现统一由带证明的 `Heartbeat` 完成。需要主服协调的控制请求（如玩家 Fence）路由到本机记录的 leader；`Redirect`、`TreeUpdate`、`LeaseRequest`、`LeaseGrant` 仅保留枚举号用于旧报文优先级兼容。
- 建议把 `Nodes` 配置为奇数个投票节点，避免偶数节点在分区时无法形成多数派；运行时遇到偶数节点会打印警告。

### 2.2 数据面：静态脊树与批泛洪

数据面不依赖主服，也不使用 `TreeUpdate` 动态改树：所有成员按 `NodeId` 升序构造固定 B 叉脊树（`Spine.Fanout`，默认 5；30 节点树高 2，`ids[0]` 为拓扑根，与主服身份无关）。对 `i > 0` 有 `parent(i) = ids[(i - 1) / fanout]`，每个节点稳态只与主父及直接子节点保持连接（根只连子节点）。每个非根节点按同父兄弟、同层相邻父组节点、祖先节点的顺序生成备父候选；主父连接缺失时按 `NodeId` 错峰尝试拨号备父，成功后以 `SpineAttach`/`SpineAck` 建立临时父边，主父恢复后清理冗余备父连接。

- **连接与路由**：稳态每节点 `1 父 + ≤Fanout 子`（默认 ≤6 条连接），主父失效切换期间瞬时多 1 条临时边；逐跳单播（投票响应、`RequestRange`、快照分页请求、`SpineAttach`、Fence 协调）按静态树计算下一跳，目标在子树内下行走对应子节点，否则上行父节点或当前临时父；泛洪沿所有树边（含临时边）转发且不回发入口邻居，按 `(source, msgId)` 做 TTL 与 LRU 去重（`Spine.MaxHops` 默认 12，LRU 容量 `Spine.FloodDedupEntries` 默认 4096）。
- **批认证（`OriginBatch`）**：本地提交的 `ChangeSet` 先与业务事务一起写入 `_sync_journal`，worker 在 `Transport.BatchWindowMs`（默认 2ms）窗口到期或满额时读取连续 `seq`，按 `Transport.MaxBatchLeaves`（默认 128，硬上限 128）与 `Transport.BatchBytes`（默认 256 KiB）封批。批内叶编码会清零 `ChangeSet` 内的单条签名，使用域分离的 BLAKE2b Merkle 树（叶域 `LOI-SYNC-BATCH-LEAF-V2`、内部节点域 `LOI-SYNC-BATCH-NODE-V2`，奇数层末叶直接提升）；批头包含 `dataset/origin/firstSeq/lastSeq/leafCount/payloadBytes/root` 并用 origin 身份做 Ed25519 签名（域分离 `LOI-SYNC-BATCH-HEADER-V2`）。`seq` 区间必须连续，不连续变化拆成不同批。
- **Pack 加密**：多个 `BatchEnvelope` 合并为一个 `Pack`（每包最多 `kMaxPackEnvelopes = 32` 个 envelope，整包明文不超过 `Transport.PackBytes` 默认 1 MiB，且不超过 `MaxFrameBytes - 256`），按 `(dataset, origin, firstSeq)` 稳定排序；整个 pack 作为单个 `MessageType::Pack` 加密帧做一次 XChaCha20-Poly1305，内部每个 envelope 仍独立保留批头签名与 Merkle 根。
- **泛洪转发与去重**：节点收到 `Pack` 后先按缓存键 `(dataset, origin, firstSeq, lastSeq, root 前 16 字节)` 做短期去重（最多 1024 条），再校验来源签名、Merkle 根或部分叶证明、行结构与 HLC 窗口；通过校验的 envelope 原样重新打包并转发给除入口外的所有邻居（中间节点不重签、不改写 payload），随后按数据集合并进入应用流程。未知 origin 公钥的 envelope 最多暂存 64 条，10 秒内等待 `IdentityAnnounce` 钉住公钥后重试，超时丢弃并告警。
- **缺口补齐**：邻居周期性（约 1 秒节流）交换 `Vectors`，携带每 `(dataset, origin)` 已应用序号与 journal 区间（`minSeq/maxSeq/floorSeq`）。发现缺口且区间未裁剪时发送 `RequestRange`：对自身 origin 直接读 journal 构 `FULL` envelope；对其他 origin 优先命中内存批缓存（每 `(dataset, origin)` 最多 64 条、总计 512 条），用缓存的批头与叶哈希构造 `FULL`/`PARTIAL` envelope（`PARTIAL` 每叶附 Merkle inclusion proof）。若所需区间已低于对端 floor 或超出可用日志，转走 3.4 节的 `SnapshotManifest` 流程。
- **控制与快照帧**：选主、心跳、Fence、摘要等控制消息按控制档发送；`Pack` 走数据档；快照 manifest/page 走快照档并限频拉取，见 3.4 节。

### 2.3 冲突与收敛

- 每个数据集独立维护变更日志，`(origin, seq)` 全局唯一标识一条 `ChangeSet`；`seq` 按来源严格递增。
- `Pack` 中 envelope 验签通过后先转发、再按 `(dataset, origin)` 进入 `pending`；仅当 `seq == applied + 1` 时按连续批次在单个 SQLite 事务内应用业务行、journal 与 `applied`，不会出现“应用了一半”的中间态。重复或过期的 `seq` 幂等忽略；超前到达的条目暂存（每 origin 最多 512 条，超出丢弃最大 seq）并向来源请求缺口。
- 连接建立后双方交换 `SchemaList`；若同名表指纹与本机不一致，该数据集在该连接上标记为 `blockedDatasets`，后续向量、批、快照页与摘要均不再处理，并记录 `DatabaseSync schema mismatch ... dataset rejected` 错误日志，避免结构差异导致错误物化。
- 同一 `Pack` 可能包含多个数据集/多个 origin 的 envelope；应用前按数据集合并，各自进入独立的串行应用流程。

### 2.4 内部模块、锁层级与 asio 事件驱动

`SyncService.cpp` 仅保留 `SyncService` 门面、`Impl` 组合根与 `start`/`stop`，内部实现拆分在 `src/LOICollectionA/data/sync/internal/`（私有头，不进入公共 include）：

| 文件 | 职责 |
| --- | --- |
| `SyncService.cpp` | 门面、组合根、身份/信任库加载与启动停止 |
| `SyncCore.{h,cpp}` | 运行时上下文、配置、`SpineTopology`、`FloodDedup`、worker 线程池与 I/O 线程 |
| `SyncTopology.{h,cpp}` | 静态 B 叉脊树：父/子/邻居/备父/下一跳与最大跳数计算 |
| `SyncFrame.{h,cpp}` | 帧封装、`Connection`（三档优先级发送队列、会话加解密、读写定时器与取消互斥） |
| `SyncLink.{h,cpp}` | accept/connect 回调接入、握手、连接表、泛洪/逐跳路由/回复、发送队列与读截止定时器 |
| `SyncControl.{h,cpp}` | 完整 Raft 风格选主（PreVote、持久化 `term`/`votedFor`、日志新旧比较、心跳租约与法定人数确认、主服退位）、心跳水位聚合、裁剪建议、玩家 Fence 的 prepare/promise/grant 协调与 `fences.txt` 持久化 |
| `SyncData.{h,cpp}` | `Pack` 验签与泛洪转发、按 `(dataset, origin)` 顺序批应用、Merkle 批缓存、延迟等待公钥包、向量/缺口请求、快照物化/分页/安装、摘要修复、日志裁剪 |
| `SyncBatch.{h,cpp}` | `BatchHeader`/`BatchEnvelope`/`Pack` 编解码、Merkle 根/证明、批头签名与验证、摘要叶子哈希 |
| `SyncJournal.{h,cpp}` | SQLite 侧 `_sync_*` 表结构、journal/applied/compaction/schema 读写、批量版本预载、裁剪与 GC |
| `SyncCapture.{h,cpp}` | 业务事务提交时的逻辑变更捕获、行合并、xuid 规范键与玩家 Fence 写入校验 |
| `SyncExecutor.{h,cpp}`、`SyncTransport.{h,cpp}`、`SyncAsioExecutor` / `SyncAsioTransport` | 可注入执行器与传输接口及生产 asio 实现（I/O 线程、worker 线程池、accept/dial 与定时器） |

**并发模型**：`SyncService` 通过 `SyncNodeDeps` 注入执行器与传输；默认 `defaultSyncNodeDeps()` 使用 asio。`AsioExecutor` 在 `io_context` 上运行 `Transport.IoThreads`（默认 2）条 I/O 线程，并在 `asio::thread_pool` 上运行 `Transport.WorkerThreads`（默认 4）条 worker 线程；`AsioTransport` 另有独立 `io_context` 线程处理 accept/dial 回调。`SyncLink` 读写循环通过 `postIo` 调度，对非阻塞 `ISyncSocket` 轮询 `readSome`/`writeSome`，遇到 would-block 时以 10ms 定时器让出；握手、验签、批应用、快照物化/安装、摘要与裁剪提交 worker 或数据集串行锁内执行。控制面消息在 I/O 线程直接分发给 `SyncControl`（内部统一 `mControlMutex` 保护）；数据面 `Pack` 与快照页分发到 worker 处理。每个数据集按名称哈希映射到 16 条串行应用锁（`SyncData::stripeFor`），同一数据集同一时刻只执行一个批事务。

**队列与锁约束**：连接发送队列在 `Connection::queueMutex` 下分控制/数据/快照三档：控制档上限固定 256 KiB 且不受总队列限制，数据档与快照档共享 `Transport.QueueBytes`（默认 4 MiB）上限；`dequeueSealed` 在 `Connection::sendMutex` 下逐帧加密。读写截止定时器由 `Connection::timerMutex` 保护，`AsioTimer` 自身互斥保护取消与回调，避免跨线程取消竞态；写方向按 `Transport.WriteStallMs` 监控停滞，读方向使用 `Transport.FrameDeadlineMs` 绝对截止。持有数据集串行锁期间不获取连接锁、不发网络消息；发送、标记 dirty 均在释放锁后执行。

### 2.5 协议与消息类型一览

- **握手（明文帧）**：`Hello`（`version = 3`，节点身份/时间戳/nonce/长期 Ed25519 公钥/临时 X25519 公钥）→ `Auth`（响应方身份/`authProof`/`sigR`）→ `Ready`（发起方 PSK 证明与 `sigI`）→ 加密通道上的 `Ready("ok")` 确认。握手帧硬上限 64 KiB，明文帧体为 `[u32 type][u32 payloadLen][payload]`。
- **加密帧**：`[u32 length][u32 epoch][u64 seq][ciphertext + 16B tag]`，明文为 `[u32 MessageType][payload]`；AAD 绑定 epoch/seq，类型对传输层加密隐藏。`MessageType` 分组如下：
  - 控制/选主：`VoteRequest=10`、`VoteResponse=11`、`Heartbeat=12`、`HeartbeatAck=13`、`PreVoteRequest=44`、`PreVoteResponse=45`；`Ready=3`、`IdentityAnnounce=43` 用于连接与公钥公告。
  - 数据面：`Vectors=20`、`ChangeBatch=21`、`RequestRange=22`、`Ack=26`、`SchemaList=27`、`Pack=31`、`DigestSummary=37`。
  - 快照：`SnapshotManifestRequest=42`、`SnapshotManifest=39`、`SnapshotPageRequest=40`、`SnapshotPage=41`。
  - 拓扑与 Fence：`SpineAttach=32`、`SpineAck=33`、`FencePrepare=34`、`FencePromise=35`、`FenceGrant=36`。
  - 保留/兼容：`SnapshotRequest=19`、`SnapshotBegin=23`、`SnapshotChunk=24`、`SnapshotEnd=25`、`TreeUpdate=14`、`LeaseRequest=15`、`LeaseGrant=16`、`Redirect=17`、`DigestMismatch=38`、`Ping=29`、`Pong=30`、`Error=28` 等，仅保留编号或错误提示用途。

## 3. 一致性模型

### 3.1 逻辑变更日志

同步不复制物理块或 SQL 行（`BlockId` 本地自增、side 表名含本地根块 ID，跨库没有意义），而是记录逻辑行变更：

| 字段 | 说明 |
| --- | --- |
| `table` | 逻辑表名（`TypedTable` 的类型名或 `@timefold:<名称>`） |
| `key` | 规范行键（见第 4 节） |
| `kind` | `Upsert` 新增/更新、`Delete` 删除（墓碑）、`Clear` 清表 |
| `cells` | 被修改列的 `BlockProp` 列表（列号 + 值） |

捕获发生在最外层 `WriteBatch` 提交时，与业务数据写入处于同一个 SQLite 事务：提交前把合并后的 `ChangeSet` 追加到 `_sync_journal`，同时更新 `_sync_applied` 与 HLC 状态；事务回滚则整批丢弃。嵌套事务（SAVEPOINT）只合并进外层缓冲，不单独产生日志。读取远端数据时开启 `ApplyGuard`，应用过程本身不会被再次捕获。

### 3.2 HLC 与单元格 LWW

- 每个数据集维护一个混合逻辑时钟 `Hlc{wall, logic}`：本地写入推进 wall，收到远端变更时 `observe` 取最大值并推进，保证因果顺序在物理时钟偏差下仍单调。
- 冲突粒度是**单元格**：`_sync_cells(table, key, col)` 记录最近一次写入的版本 `CellVersion{fence, wall, logic, node}`。启用玩家 Fence 时先比较 `fence`，再按 `wall → logic → node` 字典序，较大者胜出；未启用 Fence 或非玩家行的 `fence` 为 0。
- 删除以 `col = -1` 的墓碑记录，后续更新的单元格版本高于墓碑时行会重新出现；`Clear` 按表的清表版本处理。
- 由于按单元格独立比较，不同服务器修改同一行的不同列可以合并保留，而不是整行互相覆盖。
- 本地 `ChangeSet` 捕获时会在原事务内生成单条 Ed25519 签名并写入 journal（供补发与旧 `ChangeBatch` 兼容）；封入 `OriginBatch` 时清零叶内签名，改由批头签名与 Merkle 根提供批级来源认证，避免重复签名开销。

### 3.3 顺序、幂等与去重

- `_sync_journal(origin, seq, hlc_wall, hlc_logic, payload)` 保存编码后的 `ChangeSet`，既是补发与快照水位证明的数据来源，也是新节点追赶快照的依据；`_sync_applied` 记录各来源最大连续已应用序号。
- 应用顺序按 `(dataset, origin)` 严格串行：`ingestChangeSets` 把 `seq <= applied` 的条目幂等丢弃；`seq == applied + 1` 的条目组成连续批次，在一个 SQLite 事务中通过 `applyBatchMany` 写入业务表、`_sync_cells`、journal 与 `applied`；超前的 `seq` 暂存在 `pending`（每 origin 上限 `kMaxPendingPerOrigin = 512`，超出丢弃最大 `seq`），并在缺少 `applied + 1` 时沿入口连接（或按树路由）发送 `RequestRange`。
- `Pack` 转发发生在验签与内容校验通过之后、落盘应用之前：这减少转发延迟并避免中继节点因等待落盘阻塞；下游节点依靠 `seq` 连续性与幂等 `applied` 处理乱序、重复与多路径到达。
- **批量版本预载**：`applyBatchMany` 先按表收集批次内所有行键，通过 `SyncJournal::readCellVersionsBatch`（500 占位符分块 `IN` 查询）一次性预载版本，在内存中判定 LWW 与过期写入护栏后再逐格写回 `_sync_cells`；同批同键重复行与 TimeFold 行共享更新后的内存版本表。
- **签名与摘要边界**：`batchLeafHash` 对规范编码后的叶载荷加域分离标签求 BLAKE2b 哈希，`batchMerkleRoot` 构造根；批头 Ed25519 签名覆盖 `dataset/origin/firstSeq/lastSeq/leafCount/payloadBytes/root`。`verifyBatchEnvelope` 同时校验叶数、序列连续性、载荷预算、签名与完整根/部分证明，任一失败整 envelope 丢弃并计入 `verifyFailures`。直接走旧 `ChangeBatch` 的路径仍按单条 `ChangeSet` 签名验证。

### 3.4 快照安装、摘要修复与日志裁剪

#### 3.4.1 快照触发与分页协议

- **触发**：`Vectors` 交换后 `requestMissing` 发现某 origin 的 `floorSeq > 0 && 本地 applied < floorSeq`，或 `本地 applied + 1 < minSeq`（所需 journal 区间已被裁剪）时，向该 origin 发送 `SnapshotManifestRequest(dataset, origin)`；摘要失配且无法通过增量补齐时同样请求 manifest。`origin` 必须等于目标节点自身 ID（快照只能由 origin 提供）。
- **物化与 manifest**：提供方调用 `ISyncSource::snapshotPage(dataset, self, afterKey, 128)` 按 `(table, key)` keyset 游标导出仅属于自己的当前存活行与墓碑（SQLite 与 JSON 实现语义一致，`nextKey` 对调用方不透明），按 `Repair.SnapshotPageBytes`（最小 4096）组织页；每页编码为 `ChangeSet{origin=self, seq=0, hlc={}}`（只含行），页哈希为 `batchLeafHash(encoded)`。总页数上限 16384，总字节不超过 `Repair.SnapshotStageBytes`（默认 64 MiB）。`generation` 在同一节点内每次物化自增；`watermarkSeq` 取提供方本地 `applied[self]`；`root = batchMerkleRoot(页哈希)`；`SnapshotManifest` 添加版本与签名（域分离标签 `LOI-SYNC-SNAPSHOT-V2` 覆盖 dataset/origin/generation/watermarkSeq/pageCount/totalBytes/root）。页数据保存在提供方内存 `mSnapshotOut[dataset]` 供分页请求读取，新请求覆盖同数据集旧 generation。
- **接收校验**：只接受 `sourceNode == manifest.origin` 的 manifest，校验 dataset 允许且未被 schema 阻断、manifest Ed25519 签名（origin 公钥已配置或钉住）、`pageCount <= 16384`、`totalBytes <= SnapshotStageBytes`、本地 `applied[origin] <= watermarkSeq`（否则作为过期 manifest 忽略），并检查并发进行中入站快照数不超过 `Repair.MaxInboundSnapshots`（默认 2，空快照不计）；相同 generation 与 root 的重复 manifest 忽略，不同 generation 覆盖旧暂存。
- **分页拉取与续传**：接收方在内存 `mSnapshotIn` 暂存已校验页；每 origin 同时在途最多 2 页，未响应页 5 秒后重试；`Repair.SnapshotResumeWindowMs`（默认 600000ms）内无进展则丢弃暂存并告警。请求页按 `totalBytes / pageCount` 估算字节从 `Repair.MaxInboundSnapshotBytesPerSecond` 令牌桶扣费（0 不限），扣费失败时累计 `repairThrottled` 并在下一 tick 重试。`SnapshotPage` 响应携带 generation、页号、单个页 `ChangeSet` 与页哈希；接收方校验页哈希、generation、页号、来源与 origin 均等于 manifest.origin，且单快照累计暂存不超过 `SnapshotStageBytes`。
- **空快照**：`pageCount == 0` 的 manifest 不请求页；在 tick 中直接以空行集执行安装（`Repair.InstallSnapshot` 开启时），用于 origin 已无单元格但水位需推进（如裁剪后）的场景。
- **安装**：所有页到齐后重算页 Merkle 根并与 `manifest.root` 比对，不一致则计入 `verifyFailures`、告警并丢弃会话；一致后按页序解码行并调用 `ISyncSource::installSnapshot(dataset, origin, rows, watermarkSeq)`。数据源在单个事务中：
  1. 再次确认本地 `applied[origin] <= watermarkSeq`；
  2. 删除该 `origin` 名下全部单元格（SQLite `DELETE FROM _sync_cells WHERE node=?`；JSON `js_cells WHERE ds=? AND node=?`），从而清除墓碑被 GC 后残留的旧行状态；
  3. 以 `origin` 为来源、`watermarkSeq` 应用快照行，按单元格 LWW（及启用 Fence 时的 `fence` 优先级）只接受胜过本地剩余其他 origin 单元格的版本；
  4. 重物化受影响 `(table, key)`：若已无任何单元格则删除业务行（SQLite 同时清理对应块/属性，TimeFold 清理行；JSON 投影重建受影响表），否则按剩余单元格重建；
  5. 将 `applied[origin]` 推进到 `watermarkSeq`，并清除 `pending` 中该 origin `<= watermarkSeq` 的条目。
  安装成功后记录 `snapshotRowsReceived`，输出 `DatabaseSync installed snapshot for dataset '<name>' from origin <id>` 日志并标记数据集 dirty。`Repair.InstallSnapshot = false` 时跳过安装步骤（仍会完成接收校验并丢弃暂存）。
- **安全与限制**：manifest 只能由 origin 身份签名且页只从 origin 连接获取；页哈希与 Merkle 根保证传输内容与签名 manifest 一致，篡改/截断页不会进入安装。当前没有其他节点代签或缓存快照的路径，origin 永久离线时其名下历史单元格需等其回归或线下重建。

#### 3.4.2 摘要修复（anti-entropy）

- 周期性（`Repair.DigestIntervalSeconds`，默认 300 秒，0 关闭）对每个数据集、每个已应用 origin 计算 `OriginDigest{origin, seq, count, root}`：把该 origin 名下单元格按叶载荷 `(table, key, col, fence, wall, logic, node)` 做域分离（`LOI-SYNC-CELL-V2`）哈希并按 Merkle 树求根；`seq` 为当前已应用水位。
- 通过 `DigestSummary` 发给所有已连接邻居；邻居逐 origin 比较本地 `originDigest`：count 与 root 一致则跳过；不一致则累计 `digestMismatches` 并限频告警。若本地 `applied < remote.seq`，向 `remote.origin` 发送 `RequestRange` 拉取增量；否则（水位相同或本地更高但内容不同）向 `remote.origin` 请求 `SnapshotManifest` 重新校准该 origin 状态。
- 摘要仅用于发现同水位内容分歧，不能替代 `Vectors`、`RequestRange` 与快照安装；摘要计算在 worker 的周期任务中执行，按表读取本地版本集合。

#### 3.4.3 日志裁剪、压缩水位（floor）与版本表 GC

- **裁剪水位建议**：主服在每轮心跳发送前统计上一轮心跳 ack 到的各节点 `applied` 向量（逐 origin 取最小值），并考虑 `Journal.OfflineGraceMinutes`（默认 30 分钟）：在线或未超过宽限期的未上报节点按 0 处理以阻塞裁剪，超过宽限期的离线节点不阻塞（记录落后状态）；`OfflineGraceMinutes = 0` 表示离线节点永久阻塞裁剪。合并后的结果写入下一轮 `Heartbeat.applied` 作为 `trimAdvice`；缺少上一轮 ack（例如首次心跳）时，宽限期内的参与节点按未上报处理为 0。
- **节点裁剪**：每个节点每 30 秒调用 `trimJournals`，对每个 origin 取 `safe = min(本地 applied, trimAdvice[origin])`；时间目标为 `min(safe, journalWallCutoff(now - RetentionHours))`，条数目标为 `journalCountCutoff(MaxEntries)`（某 origin 日志超过 `Journal.MaxEntries` 时强制裁剪仅保留最新条目，不受离线节点约束，溢出区间由快照兜底）；目标取两者较大值且仅在超过现有 floor 时调用 `trimJournal`，在同一事务删除 `seq <= target` 日志并写入 `_sync_compaction(origin, seq, wall, logic)`（`(wall,logic)` 取自被删最大序号条目；JSON 写入 `js_state` 的 `floor:<origin>`）。
- **版本表 GC 与守卫**：`retentionHlc = min(所有已出现 origin 的 floor (wall,logic))`；只要任一已知 origin 缺少 floor 就跳过本轮 GC。保留当前存活行所有列的版本与仍参与 LWW 判定的墓碑；可回收 `(tbl,key)` 已不存在于当前业务表（或列已不在表结构）且 `(wall,logic) <= retentionHlc` 的 `_sync_cells` 行。应用远端写入时若本地查不到该 cell 版本且 incoming `(wall,logic) < retentionHlc`，视为已压缩墓碑上的过期写入丢弃并计入 `staleRejected`。
- **已裁剪区间处理**：`Vectors` 携带每个 origin 的 `floorSeq`；发现本地已应用低于对端 floor 或请求区间被裁剪时转入 `SnapshotManifest` 流程，避免对已删除日志静默返回空区间。

### 3.5 聚合表（TimeFold）

TimeFold 表以 `@timefold:<名称>` 登记到同步层，行键为分桶键。开启同步后：

- 原生的增量 SQL（`col = col + delta`）在捕获路径中改为“读当前值 → 写绝对值”，保证每个变更携带完整绝对值而不是相对增量；
- 远端应用直接以 LWW 写入该绝对值，多服并发累加不会因重复应用而放大；
- TimeFold 在 `open` 时自动登记 schema，无需业务模块额外处理。

### 3.6 可观测性与指标

`SyncRuntime` 维护进程内原子计数，`SyncRuntime::metrics()` 返回 `SyncMetrics` 快照：`applyRows`（应用并真正修改本地状态的行数）、`applySkipped`（因 LWW/墓碑版本落败而跳过的行数）、`staleRejected`（低于压缩保留水位被丢弃的行数，同时保留每数据集 `DatasetState::staleRejected`）、`policyRejected`（被表策略拒绝的远端或本地写入）、`journalTrimmed`（裁剪删除的日志条数）、`cellGcRows`（GC 移除的 `_sync_cells` 行）、`snapshotRowsSent` / `snapshotRowsReceived`（快照页收发行数）、`verifyFailures`（握手/批次/清单/页/身份校验失败次数）、`rateLimited`（入口受限与握手并发/速率限制命中次数）、`digestMismatches`（摘要失配次数）、`fenceAcquired` / `fenceRejected` / `fenceTimeouts`（Fence 就绪、拒绝与超时次数）、`lastApplyLagMs`（最近一次接收远端 ChangeSet 时本地时间与 HLC wall 的正差值）、`lwwOverwrites`（远端单元格以不同节点更高版本覆盖本已有单元格的格数）、`snapshotBytesSent` / `snapshotBytesReceived`（快照页收发字节数）、`repairThrottled`（受 `Repair.MaxInboundSnapshotBytesPerSecond` 限流推迟的页请求轮次），以及 `datasets` 中每数据集的 `applied`（各来源已应用最大 seq 的本地最大值）、`floors`（有压缩水位来源数）、`journalEntries`（现存日志区间条数估算）、`cellRows`（`_sync_cells`/`js_cells` 当前行数），并附带 `appliedVector` / `floorVector` 供诊断输出。`SyncRuntime::diagnostics()` 按 `Diagnostics.Format` 输出单行文本（`Text`，含多行 `dataset ...` 明细）或单行 JSON（`Json`，字段与 `metrics()` 对齐），包含全部全局计数与每数据集向量、floor、日志条数、单元格数；`diagnosticsJson()` 始终返回 JSON，便于日志采集或外部指标抓取。集群连接与角色诊断由 `SyncControl::logClusterProbe()` 周期输出（约 30 秒，含在线节点数、role、leader、term、epoch、parent/tempParent 与离线节点列表）。

`DatabaseSyncDriver` 启动后以 `Diagnostics.IntervalSeconds`（默认 60 秒）周期调用 `diagnostics()` 写入日志；当 `verifyFailures`/`rateLimited` 新增或 `lastApplyLagMs > LagWarnMs` 时输出一次告警，告警间隔受 `Diagnostics.AlertThrottleSeconds` 节流，线程在 `stop()`/`shutdown()` 时通过条件变量唤醒并 `join`。

`SyncRuntime::explainRow(dataset, table, key)` 返回 `RowExplanation`：数据集/表/键、行是否处于墓碑状态与 `tombstoneVersion`，以及每个存在值或版本的列 `ColumnExplanation{column, value, version, hasVersion}`；SQLite 数据源读取当前物化行与 `_sync_cells` 版本（含 `col = -1` 墓碑），JSON 数据源读取 `js_cells` 槽位的 `tag` / `value` / 版本与墓碑，用于定位“为什么是这个值赢”。`ISyncSource::cellCount()` / `explainRow()` 为数据源扩展点，默认实现分别返回 0 与 unsupported。

### 3.7 可同步表策略与设计约束

`SyncTablePolicy` 默认 `Lww`，可通过配置 `DatabaseSync.Policies`（每项 `Dataset` / `Table` / `Policy`，`Policy` 取 `Lww`、`SingleWriter`、`KeyOwner`、`LocalOnly`）或代码 `SyncRuntime::setTablePolicy(dataset, table, policy)` 声明；`tablePolicy()` 查询当前策略，`tableOwner(dataset)` 固定取配置 `Nodes` 列表首个节点的 ID（列表为空回退本节点、`config.nodeId`），规则固定不随选举变化。

- `LocalOnly`：捕获路径（含 SQLite `recordRow` 与 JSON `commitLocalRowsLocked`）跳过该表，不写日志、不产生 `ChangeSet`；应用路径遇到该表远端行直接拒绝并累加 `policyRejected`（本地捕获跳过不计数）。
- `SingleWriter`：应用路径只接受有效写入来源 `row.origin`（行未带 `origin` 时取 `ChangeSet.origin`/版本 node）等于表 owner 的行，其余拒绝并累加 `policyRejected`；捕获路径与 JSON 本地提交同样拒绝非 owner 的本地写入（回滚并累加 `policyRejected`）。快照行携带的是快照提供方节点 `origin`，因此 `SingleWriter` 表的快照应由 owner 提供。
- `KeyOwner`：按 `(dataset, table, key)` 使用 rendezvous 哈希在配置 `Nodes` 中确定该行的唯一归属节点（结果与节点在配置中的顺序无关、跨节点一致），`SyncRuntime::rowOwner(dataset, table, key)` 可查询归属。捕获路径与 JSON 本地提交只允许归属节点写入该行，否则回滚并累加 `policyRejected`；应用路径只接受有效写入来源等于该行归属节点的行，其余拒绝并累加 `policyRejected`。同一行在任意时刻只有一个写者，不产生 LWW 覆盖或丢失更新；适合余额、库存、挂单等按行共享的可变状态，但要求业务把写入路由到归属节点，且同一事务只能修改归属本节点的行（`l:<nodeId>:...` 本地行也按此规则判定，建议为 `KeyOwner` 表提供稳定跨服键如 `x:<xuid>` 或业务唯一键）。
- `Lww`：执行第 3.2 节的单元格 LWW 与墓碑规则，无额外限制。

可同步表设计约束：

- **禁止非交换写**：同步传输的是最终绝对值，业务不得把 `col = col + delta`、`max(col, x)` 等依赖执行顺序/执行次数的相对写暴露给同步层（TimeFold 已在捕获层改写为绝对值）；需要累加的语义应拆成独立事件行或单写者维护。
- **金额/库存使用单写者或预留**：余额、库存、货币等不可并发的字段应声明为 `SingleWriter` 并由 owner 统一写入、声明为 `KeyOwner` 并按行路由到归属节点写入，或使用预留/流水账（先扣减自己节点的预留额度再写绝对值），避免并发 LWW 覆盖造成超卖或丢失更新。
- **唯一键冲突胜出规则**：不同节点同时插入相同规范行键时不做业务合并，按逐单元格 LWW 裁决，版本 `(fence, wall, logic, node)` 较大者胜出（未启用 Fence 时 `fence = 0`；`wall` 相同比 `logic`，再比 `node`）；唯一键/索引约束由业务层设计，冲突的失败结果可能在收敛后以胜出方为准。
- **策略适用场景**：`SingleWriter` 适合单一权威维护的全局配置开关或整表单写表；`KeyOwner` 适合按行共享、不可丢失更新的余额、库存、挂单、计数等可变状态；`LocalOnly` 适合本机缓存、日志、仅本服有效的状态；`Lww` 适合可交换的独立字段（玩家资料、公告、集合成员等）。策略只约束同步层，不替代业务事务与权限校验。

### 3.8 玩家写栅栏（PlayerFence，可选）

`PlayerFence.Mode` 默认 `Off`；启用 `BestEffort` 或 `Quorum` 后由主服为每个 `xuid` 分配单调代次 `fence = (term << 32) | counter`（同一 term 内 `counter` 递增；`counter` 溢出或 term 过大时拒绝授予并告警），节点把 `xuid fence holder` 持久化到运行目录 `fences.txt`。

- **获取流程**：`SyncRuntime::claimPlayer(xuid, uuid)` 在完成本地身份映射与表数据认领后调用 `SyncControl::requestFence(xuid)`；非主服把 `FencePrepare(flag=true)` 路由到当前 leader，leader 在租约有效时生成新 fence 并本地持久化。`BestEffort` 直接广播 `FenceGrant(flag=false)` 更新所有节点；`Quorum` 广播 `FencePrepare(flag=false)`，节点确认消息来自当前 term 的 leader、且本地没有更高 fence 时持久化并回 `FencePromise(flag=true)`（携带本地各 origin 已应用向量的最小值作为封存水位）。leader 收齐多数派（含自身）promise 后取各节点水位的逐 origin 最小值，持久化并定向发送 `FenceGrant(flag=true)` 给 holder、向全网广播 `FenceGrant(flag=false)`；未达多数派则在 `PlayerFence.TimeoutMs` 后失败。
- **就绪与本地写入**：holder 收到 grant 后创建 `FenceWait`，`tick` 中等待本地已应用向量覆盖封存水位后才把该 `xuid` 标记 ready（超时累计 `fenceTimeouts`）；`Quorum` 模式要求 ready 才允许写入。捕获层对规范玩家行（`x:<xuid>`）在写 `_sync_journal` 前调用 `authorizePlayerWrite`：节点必须是当前 holder、fence 非零，`Quorum` 还需 ready；否则回滚本地事务并累计 `fenceRejected`，成功则把当前 fence 写入 `row.fence`。
- **远端应用**：远端玩家行带 `row.fence` 时调用 `acceptRemoteFence`：若本地已知该 xuid 的 fence 且 `row.fence < 本地 fence`，拒绝该行并累计 `fenceRejected`；本地尚无记录时接受。启用后 `CellVersion` 先比较 `fence` 再比较 `wall/logic/node`，非玩家行 fence 为 0。
- **边界与风险**：`BestEffort` 不等待多数派确认与水位追平，分区时可能出现多个 holder，仅用于降低切服竞态；`Quorum` 在无多数派时拒绝玩家写入。旧 holder 在分区期间已完成的本地写入与业务副作用不会自动撤销，重连后其携带旧 fence 的远端行会被拒绝，需业务接受“写失败/回滚”语义并以规范玩家键写入；该模式默认关闭。

## 4. 身份模型（XUID）

各服玩家 UUID 由各自存档生成，跨服并不唯一，因此同步层以 BDS 正版登录提供的 `xuid` 作为跨服规范身份，`uuid` 只在本机使用。

### 4.1 xuid 扩展列

- 所有玩家相关表在枚举**末尾**追加可选列，保持 `Version` 不变，从而兼容既有数据库：列数变化只会触发 `schemaDirty` 并重建 side 表、保留存量数据；
- 玩家主表追加 `xuid` 列（如 `Wallet`、`Mute`、`Language`、`Notice`、`Pvp`、`Tpa`、`Chat` 标题表等）；
- 引用玩家的列追加 `<列名>_xuid` 配对列（如 `author_xuid`、`target_xuid`、`owner_xuid`、`buyer_xuid`、`seller_xuid`、`sender_xuid`、`data_xuid` 等）；
- 写入行时，若 `xuid` 列缺失，存储层按行键查本地身份库自动补齐；`*_xuid` 列则根据对应来源列的值查身份库补齐。查不到则留空，不强制依赖。

### 4.2 规范行键与玩家认领

对含 `xuid` 列的玩家主表，日志行键按以下规则生成：

| 键形态 | 含义 |
| --- | --- |
| `x:<xuid>` | 已知 xuid 的规范玩家行，跨服唯一 |
| `l:<nodeId>:<rowKey>` | 尚无 xuid 的本地行，只在本节点有效 |
| 原始行键 | 非玩家表（记录、引用、市场商品等），使用天然键 |

当玩家首次在某个节点登录时，`PlayerJoinEvent` 回调会记录 `uuid ↔ xuid` 映射，并调用 `SyncRuntime::claimPlayer`：

1. 若该表已存在 `x:<xuid>` 行，则把它合并到本地 UUID 行（保留本地已有列值，缺失列由规范行补入），随后删除规范键行；
2. 本地 UUID 行之后作为普通本地行正常写入与同步；
3. 离线玩家、模拟玩家不参与身份绑定；查不到 xuid 的数据仍按本地键同步，不会丢失。

### 4.3 本地身份库

`data/sync/identity.db` 是每个节点独立的 SQLite 文件，维护 `local_uuid ↔ xuid` 映射与玩家名，**不会**被复制到其他节点；每个节点在自己的玩家登录后各自积累映射。

## 5. 配置

`ServerConfig.DatabaseSync` 位于 `config.json`，关闭时（`Enabled: false`）不启动任何同步线程，也不写同步表。

```json
"DatabaseSync": {
    "Enabled": false,
    "NodeId": 1,
    "BindAddress": "127.0.0.1",
    "Port": 0,
    "Secret": "",
    "TrustOnFirstUse": true,
    "HandshakeTimeoutMs": 8000,
    "MaxConcurrentHandshakes": 64,
    "HandshakeClockSkewMs": 60000,
    "MaxHlcSkewMs": 60000,
    "Nodes": [
        { "NodeId": 1, "Address": "127.0.0.1", "Port": 0, "PublicKey": "" }
    ],
    "Datasets": [
        "data:settings", "data:blacklist", "data:mute", "data:chat", "data:market", "data:statistics", "data:tpa", "data:web"
    ],
    "Tree": { "MaxDepth": 3, "MaxChildren": 8 },
    "Election": {
        "HeartbeatMs": 500,
        "ElectionTimeoutMinMs": 1200,
        "ElectionTimeoutMaxMs": 2400,
        "LeaseTtlMs": 3000
    },
    "Journal": { "RetentionHours": 72, "MaxEntries": 200000, "OfflineGraceMinutes": 30 },
    "Transport": {
        "BatchBytes": 262144,
        "MaxFrameBytes": 8388608,
        "BatchWindowMs": 2,
        "MaxBatchLeaves": 128,
        "PackBytes": 1048576,
        "IoThreads": 2,
        "WorkerThreads": 4,
        "QueueBytes": 4194304,
        "FrameDeadlineMs": 5000,
        "WriteStallMs": 5000,
        "DurableWrites": true
    },
    "Spine": { "Fanout": 5, "MaxHops": 12, "FloodDedupEntries": 4096 },
    "Repair": {
        "DigestIntervalSeconds": 300,
        "SnapshotPageBytes": 262144,
        "SnapshotStageBytes": 67108864,
        "SnapshotResumeWindowMs": 600000,
        "MaxInboundSnapshots": 2,
        "MaxInboundSnapshotBytesPerSecond": 0,
        "InstallSnapshot": true
    },
    "PlayerFence": { "Mode": "Off", "TimeoutMs": 1500, "BatchWindowMs": 10 },
    "Diagnostics": { "IntervalSeconds": 60, "AlertThrottleSeconds": 300, "LagWarnMs": 5000, "Format": "Text" },
    "Policies": []
}
```

| 字段 | 默认值 | 说明 |
| --- | --- | --- |
| `Enabled` | `false` | 是否启用数据库同步 |
| `NodeId` | `1` | 本节点唯一 ID，必须出现在 `Nodes` 中且非 0 |
| `BindAddress` / `Port` | `127.0.0.1` / `0` | 本节点监听地址与端口；默认仅监听本机，多机部署时改为内网地址（如 `10.0.0.3`）或 `0.0.0.0` 并用防火墙限制来源；`Port` 为 `0` 时按 `24457 + NodeId - 1` 自动推导（NodeId 上限 41079） |
| `Secret` | 空 | 预共享密钥（PSK）因子，启用时至少 32 字节且需通过熵校验（不同字符 ≥10、香农熵 ≥3.5，否则拒绝启动）；所有节点必须一致。强烈建议使用 `openssl rand -hex 32` 生成的高熵随机串 |
| `TrustOnFirstUse` | `true` | 是否允许首次连接在验证签名 + PSK 通过后自动钉住对端公钥（TOFU）；设为 `false` 时只接受 `Nodes.PublicKey` 或 `trusted_nodes.json` 中已有的公钥 |
| `HandshakeTimeoutMs` | `8000` | 握手阶段单帧读取的停滞超时预算（毫秒，配置需 ≥1000，实际生效值取 min(该值, 800)），慢速滴漏不会延长超时 |
| `MaxConcurrentHandshakes` | `64` | 同时处于握手阶段的连接数上限，超过立即拒绝 |
| `HandshakeClockSkewMs` | `60000` | 握手时间戳允许的最大时钟偏差（毫秒），超窗或重放 nonce 直接拒绝 |
| `MaxHlcSkewMs` | `60000` | 远端变更批次 HLC 墙钟相对本地时间的最大允许偏移（毫秒），超出视为时钟投毒拒绝入队（0 关闭） |
| `Nodes` | `[]` | 集群静态成员列表，每项含 `NodeId`、`Address`、`Port` 及可选 `PublicKey`（对端 64 位十六进制 Ed25519 公钥）；`Port` 省略或为 `0` 时按 `24457 + NodeId - 1` 自动推导；未列出本节点时会自动补入（地址取 `BindAddress`，为 `0.0.0.0` 时记为 `127.0.0.1`） |
| `Datasets` | 八个内置库 | 参与同步的数据集名称：内置 SQLite 数据集为 `data:<数据库文件名去掉 .db>`（如 `data:settings`，旧配置裸名 `settings` 会自动规范化），JSON 数据集填 `json:cdk` / `json:notice` / `json:script` / `json:playerdata`（需显式添加，不在默认列表中）；全量复制、不做分片 |
| `Tree.MaxDepth` / `Tree.MaxChildren` | `3` / `8` | 保留字段，仅做正数校验；数据面分发拓扑由 `Spine.Fanout` 决定 |
| `Election.HeartbeatMs` | `500` | 主服心跳间隔（毫秒） |
| `Election.ElectionTimeoutMinMs` / `MaxMs` | `1200` / `2400` | 选举超时下限与上限（毫秒） |
| `Election.LeaseTtlMs` | `3000` | 主服租约时长（毫秒）：主服超过该时长未通过心跳 ack 确认多数派即记录 `(quorum lost)` 并退位 |
| `Journal.RetentionHours` / `MaxEntries` / `OfflineGraceMinutes` | `72` / `200000` / `30` | 变更日志保留小时数、单数据集最大条数（超出时强制裁剪保留最新条数），以及离线节点不阻塞裁剪的宽限分钟数（0 表示离线节点始终阻塞裁剪） |
| `Transport.BatchBytes` | `262144` | 单个变更批次的字节预算 |
| `Transport.MaxFrameBytes` | `8388608` | 单个加密帧的最大字节数，超过即拒收 |
| `Transport.BatchWindowMs` | `2` | 本地封批最长等待（毫秒）；满批立即封口 |
| `Transport.MaxBatchLeaves` | `128` | 单个 `OriginBatch` 最大条数（上限 128） |
| `Transport.PackBytes` | `1048576` | 单个 `Pack` 明文最大字节数，必须不超过 `MaxFrameBytes - 256` |
| `Transport.IoThreads` / `WorkerThreads` | `2` / `4` | asio I/O 线程数与验签/应用 worker 数 |
| `Transport.QueueBytes` | `4194304` | 单连接发送队列上限（数据档与快照档共享，控制档保留 256 KiB） |
| `Transport.FrameDeadlineMs` / `WriteStallMs` | `5000` / `5000` | 单帧绝对读取截止时间与写停滞断开阈值（毫秒） |
| `Transport.DurableWrites` | `true` | 保留字段，仅做配置映射；SQLite 持久化策略由 `ConnectionPool` 统一配置 |
| `Spine.Fanout` / `MaxHops` / `FloodDedupEntries` | `5` / `12` / `4096` | 静态脊树扇出、逐跳/泛洪 TTL 上限与泛洪去重 LRU 容量 |
| `Repair.DigestIntervalSeconds` | `300` | 摘要交换周期（秒），0 关闭 |
| `Repair.SnapshotPageBytes` / `SnapshotStageBytes` | `262144` / `67108864` | 快照分页目标大小与单个快照暂存上限 |
| `Repair.SnapshotResumeWindowMs` / `MaxInboundSnapshots` | `600000` / `2` | 断点后暂存保留时间（毫秒）与并发接收快照上限 |
| `Repair.MaxInboundSnapshotBytesPerSecond` | `0` | 接收快照的每节点入站速率上限（字节/秒，0 不限）；按页字节令牌桶限速，桶容量 1 秒预算，单页超过预算时需攒满一桶才放行，触发时累计 `repairThrottled` |
| `Repair.InstallSnapshot` | `true` | 是否允许按 origin 原子安装签名快照 |
| `PlayerFence.Mode` / `TimeoutMs` / `BatchWindowMs` | `"Off"` / `1500` / `10` | 玩家写栅栏模式（`Off` / `BestEffort` / `Quorum`）与超时；`BatchWindowMs` 为保留字段，当前栅栏请求立即发送；启用后需业务写入通过捕获层校验 |
| `Diagnostics.IntervalSeconds` / `AlertThrottleSeconds` / `LagWarnMs` | `60` / `300` / `5000` | 周期诊断日志间隔（秒）、失败/滞后告警最小节流间隔（秒，0 表示不节流）、应用滞后告警阈值（毫秒） |
| `Diagnostics.Format` | `"Text"` | 周期诊断日志格式：`Text` 为单行键值对，`Json` 为单行 JSON（字段与 `metrics()` 对齐，含每数据集 `appliedVector` / `floorVector`） |
| `Policies` | `[]` | 表同步策略声明，每项 `{ "Dataset": "...", "Table": "...", "Policy": "Lww" | "SingleWriter" | "KeyOwner" | "LocalOnly" }`；与代码 `setTablePolicy` 等价，见 3.7 节 |

部署要求：

1. 所有节点的 `Secret`、`Nodes` 列表必须完全一致，`NodeId` 与监听端口互不重复；节点公钥通过启动日志 `DatabaseSync node Ed25519 public key: <hex>` 查看；多机部署时可让各节点配置保持一致，只需修改 `NodeId` 和 `BindAddress`（改为本机内网地址；`Port` 保持 `0`），`Nodes` 每项通常只需填 `NodeId` 与 `Address`，端口按 `24457 + NodeId - 1` 自动推导，本节点条目也可省略；
2. 节点间需放通各自的 TCP 监听端口；建议 `BindAddress` 仅绑定内网地址或用防火墙限制来源；
3. 同一份 `datasets` 列表（含启用的 `json:*` 数据集）应保持一致；建议投票节点为奇数；
4. 首次启用前请备份 `data` 目录。节点各自已有的数据会在首次同步时通过日志补发或按 origin 的签名快照合并，快照只替换对应来源名下的单元格，不会互相删除整个库。

### 5.1 JSON 数据集同步

四个 JSON 数据集复用同一套选主、静态脊树批泛洪、防回声、快照与水位协议（`ChangeSet` / `RowChange`），由 `JsonSyncSource`（`kind = "json"`）负责落盘与合并，状态保存在独立的 `data/sync/json_sync.db`（不修改原 JSON 文件结构、不加保留键）：

| 数据集名 | 逻辑文件 | 业务来源 | 玩家身份规则 |
| --- | --- | --- | --- |
| `json:cdk` | `cdk.json` | CDK 插件（`ConfigPath/cdk.json`） | 新增平行数组 `player_xuid`；判重同时检查 `player`（uuid）与 `player_xuid`（xuid），旧数据无 `player_xuid` 也可正常读写 |
| `json:notice` | `notice.json` | Notice 插件公告内容（`ConfigPath/notice.json`） | 公告内容不含玩家身份；玩家“不再显示”状态存于 `data:settings` 数据集的 `NoticeTable`（已含 `xuid` 列，随 `data:settings` 同步） |
| `json:script` | `storage/script-<脚本 id>.json` | 脚本 `storage` 命名空间（`data/script/storage/`） | 按脚本隔离，不涉及玩家身份 |
| `json:playerdata` | `playerdata/<owner>/script-<脚本 id>.json` | 脚本 `playerdata` 命名空间（`data/script/playerdata/`） | `<owner>` 为 `x-<xuid>`（已记录 xuid）或 `l-<nodeId>-<uuid>`（未记录 xuid 的本机回退键）；本地目录名 `player-<uuid>` 保持不变 |

合并与冲突规则：

- **JSON Pointer 槽位 + LWW**：JSON 被展平为以 JSON Pointer（RFC 6901，`~` 转义为 `~0`、`/` 转义为 `~1`）为行键的槽位；普通对象递归到字段，普通数组以直接元素为原子槽位，标量与空对象/空数组为叶子槽位。`save()` 时只把与本地基线不同的槽位写成 `Upsert` / `Delete` 并分配连续 `seq` 与 HLC，未变化的键不会刷新时间戳。
- **确定性物化（无墓碑残留）**：读取与物化只取决于 `js_cells` 中各槽位的最终 LWW 状态（`wall, logic, node` 三元组裁决）。被墓碑覆盖的子树、被标量覆盖的旧子节点都不会出现在物化结果中，也不会留下 `null` 洞或墓碑键；同一批变更原子写入单个 SQLite 事务，并按不超过 256 行 / 1 MiB 拆成 `seq` 严格连续的批次。
- **CDK 兑换记录并集**：`cdk.json` 中各兑换码条目下的 `player` 与 `player_xuid` 数组被视为**集合**，元素以百分号编码后的独立成员键保存（`tag=2`）。两名玩家在不同服务器同时兑换同一非个人 CDK 时，两边的 `player` 与 `player_xuid` 都会合并保留，不会因并发覆盖丢失兑换记录（物化后的数组按元素字典序排列并去重）。
- **playerdata 暂存与认领（xuid 第二身份，不强制依赖）**：
  - 已知 `xuid` 的玩家数据以 `x-<xuid>` 为逻辑键同步；本机 `IdentityStore` 能查到该 `xuid` 对应的本地 `uuid` 时，立即物化写入 `data/script/playerdata/player-<uuid>/script-*.json` 并刷新内存中已打开的 `JsonStorage` 实例；
  - 若本机尚未记录该 `xuid → uuid` 映射，数据只保存在 `json_sync.db` 的槽位表中（逻辑暂存，不生成多余的玩家目录）；玩家进服触发 `claimPlayer` 时，将暂存的 `x-<xuid>` 数据与本机 `player-<uuid>` 目录中的现有数据及本机回退键 `l-<nodeId>-<uuid>` 的数据合并（远端顶层字段覆盖同名键，本地独有字段保留），把合并结果作为本地新变更广播，并迁移清理本机回退键；
  - 从未记录 `xuid` 的玩家使用 `l-<nodeId>-<uuid>` 同步，不依赖 `xuid` 也能跨服传递；一旦后续记录了 `xuid` 并认领，即自动迁移到 `x-<xuid>` 规范键。
- **回写与防回声**：远端变更应用后直接通过 `JsonStorage::writeSynced` 原子写盘并更新内存（不触发 `save()` 捕获），同时更新本地基线，避免把刚收到的远端状态再次当成本地修改广播。`JsonStorage` 写盘改为临时文件 + 原子重命名。
- **安全校验与坏数据隔离**：远端行在事务内逐行校验数据集名、逻辑文件白名单格式、Pointer 长度与深度、`tag` 范围、单值大小（≤ 1 MiB）与 JSON 合法性。**非法行只记录警告并跳过**，仍正常消费并推进该 `origin` 的 `seq` 与水位（转发时写入已过滤的空行日志或过滤后的日志），不会因单条坏数据卡住该来源后续所有变更；只有 SQLite IO/事务错误才返回失败进入重试队列。

## 6. 代码入口与接入方式

同步层位于 `src/LOICollectionA/data/sync/`，模块侧无需修改业务代码：

- `SyncRuntime::getInstance().configure(config, dataDir)`：校验配置、打开 `data/sync/identity.db`、注册 `sqlite` 数据源；
- `BlockRepository::open`：优先以 `data:<stem>`（否则回退 `<stem>`）匹配 `Datasets` 并自动调用 `mountDataset`，在库内建立 `_sync_*` 系统表并打开捕获开关；
- `TypedTable::open`：向运行时登记表结构与 `TypedTableCore`，供日志捕获、快照与远端应用使用；
- `TimeFold::open`：登记 `@timefold:<名称>` 表；
- 写路径：`TypedTable` 的单行写与 `TypedTableBatch`、`TimeFold`、`clearTypedTable` 统一经 `WriteBatch` 捕获并生成 `_sync_journal`；
- `SyncRuntime::start()` / `stop()` / `shutdown()`：由插件在 `enable`、`disable`、`unload` 阶段驱动；`SyncRuntime::metrics()` / `diagnostics()` / `explainRow()` 与 `setTablePolicy()` / `tablePolicy()` / `tableOwner()` 提供诊断、排查与策略接口；`DatabaseSyncDriver` 负责配置映射、周期诊断日志与告警节流；
- `ISyncSource` / `SyncSourceRegistry`：按数据源类型注册同步源；`sqlite`（`SqliteSyncSource`）与 `json`（`JsonSyncSource`）共用 `SyncService` 的选举、分发、快照与日志水位流程；
- JSON 接入点：`ScriptStorage::store` 调用 `jsonhook::trackScript` 绑定 `storage` / `playerdata` 文件；`CdkPlugin` / `NoticePlugin` 在 `load()` 前调用 `jsonhook::trackFile` 绑定 `cdk.json` / `notice.json`；`JsonStorage` 的 `load()` / `save()` / 析构分别触发 `onLoad` / `onSave` / `onDestroy` 钩子（均在释放文件自身锁后调用）。

## 7. 安全传输

同步协议基于 [libsodium](https://doc.libsodium.org/)（NaCl 现代维护版，经第三方安全审计）原语构建（握手版本 v3），密码学结构对标 TLS 1.3（`TLS_CHACHA20_POLY1305_SHA256`）并采用 24 字节随机基 nonce 消除 nonce 复用风险。不再使用自实现流密码拼接 HMAC，也不再共享一把对称密钥冒充任意节点。

### 7.1 长期身份与首次连接严格认证（TOFU / Pinning）

- **每节点独立 Ed25519 长期密钥对**：首次启动同步时自动生成 32 字节种子并派生密钥对，原子写入 `data/sync/node_identity.key`（十六进制种子，文件权限设为仅属主可读写），重启后保持不变。长期私钥仅用于签名，绝不参与加密或密钥协商；若文件损坏则报错拒绝启动，绝不静默重建更换身份。
- **首次连接最严验证**：握手阶段集中完成全部高成本验证——双向 **Ed25519 签名**（私钥持有证明）+ **预共享密钥 `Secret`（PSK）证明**（双因子认证）+ 时间戳新鲜度窗口（`HandshakeClockSkewMs`）+ CSPRNG 32 字节 nonce 防重放缓存。响应方在收到并验证发起方的 PSK 证明**之前**不输出任何依赖 `masterKey` 或 `Secret` 的字节（`Auth` 中的 `authProof` 与签名只覆盖不含 PSK 的握手 transcript），因此攻击者无法拿候选 `Secret` 对 `Auth` 做离线字典爆破，每次猜测都必须在线完成握手并受失败封禁与令牌桶约束。TOFU 信任项**只在签名、PSK 全部验证通过且加密确认帧互通成功后才原子写入磁盘**，未通过认证的连接绝不会污染信任库。
- **公钥钉住（Pinning）与 TOFU 两种模式**：
  - **显式 Pinning（最高强度）**：在 `Nodes[i].PublicKey` 填入对端 64 位 hex Ed25519 公钥。无论 `trusted_nodes.json` 如何，都只接受该公钥签名的握手。
  - **首次信任钉住（TOFU，`TrustOnFirstUse: true`，默认）**：对未填 `PublicKey` 的节点，第一次握手全因子验证通过后，把 `nodeId → Ed25519 公钥` 原子持久化到 `data/sync/trusted_nodes.json`（并发首次连接由文件锁内“先到先得、后到冲突拒绝”保护），并在日志打印钉住的公钥指纹供核对。此后所有重连强制要求公钥与首次钉住值一致——即使日后 `Secret` 泄露，攻击者没有首次那台服务器的 Ed25519 私钥也无法接入。信任库文件损坏时同步报错拒绝启动，不会退回 TOFU 重新学习。
  - **严格白名单模式（`TrustOnFirstUse: false`）**：禁止自动学习新公钥，只接受配置 `PublicKey` 或此前已写入 `trusted_nodes.json` 的公钥。
  - **跨分支公钥公告**：静态脊树中非直连节点不会直接握手，节点在启动与每次连接就绪时广播自签名 `IdentityAnnounce`（`nodeId`、公钥与对该绑定的 Ed25519 签名）；接收方校验签名并确认与 `Nodes[].PublicKey` 及已钉住记录无冲突后钉住，并把经单播学到的公告继续向全网扩散。配置公钥始终优先，冲突公告被拒绝并计入 `verifyFailures`，中间节点无法替换他人公钥。

### 7.2 握手流程与完全前向保密（PFS）

每次连接建立全新临时 **X25519 ECDHE** 密钥对，临时私钥用完立即 `sodium_memzero` 擦除：

1. 发起方 `I → R` 发送 `Hello`（`version = 3`，含 `nodeId`、时间戳、随机 `nonceI`、本机 Ed25519 公钥、临时 X25519 公钥）。拒绝旧版本握手，防协议降级。
2. 响应方 `R` 校验白名单、时间戳窗口、nonce 未重放、公钥钉住预检后，生成自身 `nonceR` 与临时 X25519 公钥，计算 `dh = X25519(ephSkR, ephPkI)`（libsodium 底层拒绝低阶点与全零共享秘密），通过 **HKDF-SHA256** 提取并扩展派生 `masterKey`（IKM 混合 `dh || H(Secret)`，salt 为 `nonceI || nonceR`，info 绑定完整 transcript：协议版本、双方 `nodeId`、时间戳、随机 nonce、长期公钥、临时公钥）。随后回送 `Auth`（含 R 的身份/临时公钥/nonce、仅覆盖 transcript 的 `authProof`、用 `identitySkR` 对同一 transcript 的签名 `sigR`）——**`Auth` 不含任何由 `masterKey` 或 `Secret` 派生的输出**，离线字典爆破无法以它作为判据。
3. 发起方 `I` 验证 `authProof`（常量时间比较）、`sigR` 与 R 公钥钉住；通过后发送 `Ready` 帧（内含 `pskProofI = keyedHash(masterKey, "LOI-SYNC-PSK-PROOF-I-V3")` 与绑定 `masterKey` 的 `sigI`）。
4. 响应方 `R` 验证 I 的 PSK 证明、Ed25519 签名并原子完成 TOFU 公钥落盘后，派生会话密钥并用加密通道回送 `Ready("ok")` 确认帧；发起方成功解密该帧后才把连接标记为可用（该帧同时证明 R 持有正确的 `Secret`）。

**前向保密**：会话密钥只来源于每次全新的临时 ECDH 和 PSK，长期 Ed25519 私钥只用于签名。即使未来长期私钥或 `Secret` 泄露，攻击者也无法解密此前录制下来的历史会话流量。`version` 与全部身份参数均纳入 transcript 哈希，杜绝降级与参数篡改。

### 7.3 稳态高性能加密与自动密钥轮换

- **AEAD 算法**：**XChaCha20-Poly1305-IETF**（`crypto_aead_xchacha20poly1305_ietf_*`，256-bit 密钥、192-bit nonce），单次调用同时完成加密与完整性认证。在现代 x86_64 SIMD 上吞吐达 GB/s 级，而握手期的非对称运算（亚毫秒级）只在建连时执行一次，不占用稳态同步性能。
- **帧格式**：`[u32 epoch][u64 seq][ciphertext][16B Poly1305 tag]`。明文为 `[u32 type][payload]`——**消息类型也在密文内加密隐藏**；AAD 绑定 `[epoch][seq]` 头部。固定开销仅 28 字节（低于旧版的 44 字节）。
- **nonce 构造**：`16B 派生随机前缀 || 8B seq（单调递增）`，同一密钥下 nonce 绝不重复。
- **自动 Rekey（前向链式轮换）**：单方向每发送 **65,536 帧**或累计 **256 MiB** 密文，自动通过密钥派生函数从前代密钥推出下一代密钥与 nonce 前缀，并立即擦除旧密钥；接收端在 TCP 有序流上随下一帧平滑切换新 epoch（仅在新密钥 AEAD 验证通过后才提交密钥状态，篡改 epoch 字段不会造成状态错位）。
- **双向密钥分离**：发起方发送密钥（`i2r`）与响应方发送密钥（`r2i`）由 HKDF 独立派生，互不相同。

### 7.4 入口防 DoS 与数据面内控

- **握手入口防护**：握手帧硬上限 **64 KiB**（远大于实际几百字节的握手包），接收缓冲区按**实际读到的字节分块增长**，不对声明长度提前分配内存；单帧读取停滞超时取 `min(HandshakeTimeoutMs, 800)` 毫秒，慢速滴漏（Slowloris）无法靠逐包续命；全局并发握手数受 `MaxConcurrentHandshakes` 限制，同一来源 IP 同时最多 2 个握手（`kMaxHandshakesPerIp`），并对来源 IP 施加令牌桶限速（突发 16、速率 8/s）和认证失败临时封禁（连续 5 次失败封禁 60 秒），IP 状态表有容量清理上限。被临时封禁的 IP 不会被永久拒绝，而是进入自证通道（每 2 秒 1 个令牌）：凭有效凭据完成握手即立刻解封，共享 NAT 出口的合法节点不会被他人的失败次数连坐。
- **线程与异常安全**：`SyncService` 通过 `SyncNodeDeps` 注入执行器与传输，生产默认 `AsioExecutor` 固定运行 `Transport.IoThreads`（默认 2）条 I/O 线程与 `asio::thread_pool` 的 `Transport.WorkerThreads`（默认 4）条 worker 线程，`AsioTransport` 另有一条独立 `io_context` 线程处理 accept/dial 回调；握手、验签、批应用、快照物化/安装与摘要均提交 worker 或受数据集串行锁保护。`stop()` 取消维持定时器、关闭连接与传输、回收并 `join` I/O 与 worker 线程后释放状态，不遗留脱管线程；所有握手、读循环、控制与数据分发入口均有异常兜底，畸形输入或资源异常不会触发 `std::terminate`。数据帧解码按剩余字节预算校验行数、单元格数与消息向量长度，不会因伪造的计数前缀触发超大预分配。
- **数据面防护**：除帧序号严格连续（`seq == mRecvSeq + 1`）与 AEAD 标签校验外，远端变更 `origin` 必须是 `Nodes` 白名单成员且不允许本机自源回流；HLC 墙钟偏离本地物理时间超过 `MaxHlcSkewMs` 的批次直接拒收，防时钟投毒锁死全库；批次必须通过 origin 批头 Ed25519 签名与 Merkle 根/部分证明，快照必须通过 origin manifest 签名、页哈希与 Merkle 根，解码计数均在分配前校验。快照分页请求按 `Repair.MaxInboundSnapshotBytesPerSecond` 令牌桶限流，`Repair.MaxInboundSnapshots` 限制并发入站快照数，`Repair.SnapshotStageBytes` 限制暂存与物化体积；仍建议在防火墙/安全组层面只放通集群节点的来源 IP。
- **长连接生命周期防护**：读帧时按 16 KiB 分块真实读取，每块施加 1.5 秒停滞超时（`kFrameStallMs`），只声明大帧却不发 body 的连接会被主动断开且不会预分配内存；写方向有 5 秒停滞超时，连接 60 秒未收到任何高层消息即被回收；所有告警经 5 秒窗口限频写入日志，避免攻击流量放大日志盘。

### 7.5 控制面身份绑定

- 直连单播消息（`msgId == 0`）的 `sourceNode` 必须等于该连接认证身份 `conn->nodeId`；`PreVoteRequest` / `PreVoteResponse` / `VoteRequest` / `VoteResponse` 的 `nodeId` 必须等于 `sourceNode` 且候选者/投票者不能是本机，`Heartbeat` 的 `nodeId` 与 `leaderId` 必须同时等于 `sourceNode` 且都在 `Nodes` 白名单内；多跳转发按树形转发保留原始 `sourceNode`，并依赖法定人数投票证明与可信节点边界。
- **持久化选举状态与损坏阻断**：`term` 与 `votedFor` 原子落盘到运行数据目录的 `election_state`；每次升任期、授予选票前先完成持久化再更新内存与回复。文件损坏时记录错误日志并禁止发起选举、批准预投票/正式投票与接受更高任期，避免静默重置为 0 破坏 Raft 选举安全。
- **预投票边界**：`PreVoteRequest` 的预期任期为 `term + 1`，投票者不修改自身任期与投票状态、不落盘；仅在非 Leader、最近 `ElectionTimeoutMinMs` 内未收到合法 Leader 心跳、预期任期更高且候选者日志键不落后时才签名批准。因此长期分区或重启的落后节点无法通过反复预投票推高全体任期或打断健康主服，只有达到多数派预投票才会进入正式投票。
- **日志新旧比较**：`PreVoteRequest` / `VoteRequest` 携带 `{最近观察到的最大 HLC, 最大已应用/本地 seq}` 与已应用向量；多来源数据下按该全序键比较，候选者键不小于本地键才视为不落后，避免逐来源支配关系在本地写入场景死锁。
- **Fence 身份校验**：`FencePrepare` / `FencePromise` / `FenceGrant` 要求 `sourceNode == nodeId` 且节点在 `Nodes` 白名单内；prepare 的页只接受当前 `term` 与当前 leader 发出的消息，fence 值只增不减并写入本地 `fences.txt`；`LeaseRequest` 仅保留枚举号，不再有处理路径。快照与增量处理中任何依赖 `origin` 的判断都只认 `Nodes` 白名单内的节点。
- **选举凭证**：`VoteRequest` 必须携带候选者对 `(term, candidate = self)` 的自投票签名；`PreVoteResponse` 与 `VoteResponse` 的赞成票分别附带投票者对 `(预期任期, candidate)` / `(term, candidate)` 的 Ed25519 签名；候选者集齐多数派签名后，在 `Heartbeat` 中附带这些 `VoteProof`。接收方逐票校验投票者在 `Nodes` 白名单内、公钥已配置或钉住、签名绑定当前 `term` 与候选者/Leader 身份，并确认去重后的票数达到法定人数，否则拒收该控制消息并限频告警；仅持单个合法身份的节点无法跳过投票自封 Leader，也无法伪造合法心跳或投票。
- **租约与降级**：`Leader` 只有在心跳 ack 去重节点数加自身达到多数派后才刷新 `lastQuorumAt`，超过 `Election.LeaseTtlMs` 未确认即退位并记录 `stepped down ... (quorum lost)`；`Ready` 只校验身份，不再携带或改写 term/leader；`VoteResponse` 仅由 `Candidate` 处理，`Leader` 忽略未请求的 `VoteResponse`（即使携带更高任期），`Heartbeat` 则以合法法定人数投票证明为前提，更高任期先持久化再退回 `Follower` 并接受新主。

### 7.6 安全分析与威胁边界

| 威胁 | 控制措施 |
| --- | --- |
| 非成员连接 / 中间人 / 降级 | 握手 v3 双向 Ed25519 认证 + X25519 ECDHE 前向保密 + HKDF-SHA256（混合 PSK）+ XChaCha20-Poly1305；拒绝旧版本；握手帧 64 KiB 上限、绝对停滞超时、并发与 IP 令牌桶限制；TOFU 仅在签名、PSK 与加密确认帧全部通过后落盘 |
| 伪造或篡改变更 | 本地捕获为每 `ChangeSet` 生成 Ed25519 作者签名；封批时叶内签名清零并以 origin 批头 Ed25519 签名 + 域分离 BLAKE2b Merkle 根认证；接收端按 origin 配置/钉住公钥验签并校验 `dataset/origin/seq` 连续性、叶数、载荷预算与行结构；中继节点无法伪造或替换叶 |
| 跨数据集 / 跨 origin 重放 | 变更集签名覆盖数据集名、origin、seq 与 HLC；批头签名覆盖协议域标签、dataset、origin、首尾 seq、叶数、总字节与根；快照 manifest 签名覆盖 dataset/origin/generation/watermarkSeq/pageCount/totalBytes/root；会话层另有 seq 连续、AEAD、epoch 与自动 rekey 防重放 |
| 恶意节点伪造其他 origin 或快照 | 公钥与 `NodeId` 绑定，`origin == self` 限定变更来源；每个节点只为自身 origin 导出快照，manifest 必须由 origin 自身签名且页只从该连接获取；页哈希与根拒绝截断/替换页；`IdentityAnnounce` 需自签名且与配置/钉住公钥一致，冲突计入 `verifyFailures` |
| 资源耗尽 / 解码攻击 | 握手帧与通用帧均有硬上限和字节预算校验；`OriginBatch` ≤128 叶、`Pack` ≤32 envelope 且 ≤1 MiB、快照页 ≤16384 页且总字节 ≤`SnapshotStageBytes`；pending 每 origin 512 条、批缓存 512 条、float/去重表 1024/4096、延迟包 64 条；连接发送队列控制档 256 KiB、总档 `QueueBytes`；快照拉取受令牌桶与并发上限约束 |
| 选主干扰 / 伪造 term | PreVote 需多数派且不修改投票者状态；正式投票、预投票响应与心跳均带绑定 `(term, candidate/leader)` 的 Ed25519 证明并要求法定人数；健康主服可通过租约拒绝/忽略高 term `VoteResponse`，`Heartbeat` 以法定人数证明为前提；选举状态损坏即阻断选举与授票 |
| 时钟投毒 | `MaxHlcSkewMs` 窗口校验每条远端变更的 HLC（含行级/单元格版本），握手时间戳受 `HandshakeClockSkewMs` 约束；超窗批次不计入应用 |
| 静默磁盘损坏 / 同水位分歧 | 周期 `DigestSummary` 比对 origin 摘要，发现同水位内容不同即告警并请求区间或快照；快照页哈希、根哈希与 manifest 签名通过后才安装；安装受 `applied <= watermarkSeq` 单调约束 |
| 玩家切服并发写（可选） | `PlayerFence.Quorum` 在多数派持久化新 fence 后才授予 holder，holder 等待本地水位追平；旧 holder 的分区写入因行级 `fence` 落后在接收端被拒绝并计入 `fenceRejected` |

**安全边界**：持有合法成员私钥的节点仍可以任意写自己 `origin` 的数据，并可通过丢包/拒绝转发实施拒绝服务；Fence 只能约束“谁有资格写玩家行”，无法阻止已被攻破节点在持有 fence 期间写入错误值，也无法自动撤销旧 holder 在分区期间已产生的本地业务副作用。

## 8. 运维与排查

每个启用同步的数据集内会创建六张同步系统表（无需手动维护）：

| 表 | 内容 |
| --- | --- |
| `_sync_journal` | 本地产生的逻辑变更日志（`origin, seq, hlc, payload`） |
| `_sync_cells` | 单元格级 LWW 版本与墓碑（`table, key, col, wall, logic, node`） |
| `_sync_applied` | 各来源已应用的最大连续序号 |
| `_sync_schema` | 各表结构指纹与列描述 |
| `_sync_state` | 库级同步状态（HLC、基线标记等） |
| `_sync_compaction` | 各来源的压缩水位 floor（`tbl, origin, seq, wall, logic`），`seq <= floor.seq` 的日志已裁剪 |

JSON 数据集不使用上述业务库内系统表，统一存放在 `data/sync/json_sync.db`：`js_cells`（槽位 LWW 版本与墓碑，含 `fence` 列）、`js_journal`（逻辑变更日志）、`js_applied`（各来源水位）、`js_state`（HLC、基线标记与 `floor:<origin>` 压缩水位）。

节点运行数据目录（`SyncRuntime::configure(config, dataDir)` 的 `dataDir`）下的同步相关文件：

| 文件 | 内容 |
| --- | --- |
| `sync/identity.db` | 本机 `uuid ↔ xuid` 映射与玩家名（不参与同步） |
| `sync/node_identity.key` | 本机 Ed25519 长期私钥种子（十六进制，原子写，损坏即拒绝启动） |
| `sync/trusted_nodes.json` | TOFU/钉住的对端公钥表（损坏即拒绝启动） |
| `sync/json_sync.db` | JSON 数据集的槽位、日志、水位与压缩 floor |
| `election_state` | 当前 `term` 与 `votedFor` 原子持久化文件（格式 `LOI-SYNC-ELECTION-V1 <term> <votedFor>`） |
| `fences.txt` | 玩家 Fence 表，每行 `xuid fence holder`（仅本节点视角） |

关键日志：

- `DatabaseSync node <id> became leader at term <term>`：本节点当选主服；
- `DatabaseSync node <id> stepped down at term <term> (quorum lost)`：主服在租约期内未确认多数派心跳 ack，主动退位；
- `DatabaseSync discovered leader node <id> at term <term>` / `DatabaseSync leader changed from node <old> to node <new> at term <term>`：首次发现或切换主服；
- `DatabaseSync election state file is corrupt`：选举状态文件损坏，节点拒绝发起选举或授票，需人工修复/清理 `election_state`；
- `DatabaseSync connected to node <id>` / `DatabaseSync disconnected from node <id>`：与某节点建立/断开安全连接；
- `DatabaseSync schema mismatch for <dataset>.<table> from node <id>, dataset rejected`：表结构指纹不一致，连接上该数据集被阻断；
- `DatabaseSync installed snapshot for dataset '<name>' from origin <id>`：按 origin 的快照安装成功；
- `DatabaseSync snapshot staging expired for <dataset> origin <id>`：快照暂存超过续传窗口被丢弃；
- `DatabaseSync has an even number of voters (...)`：投票节点为偶数，建议调整为奇数；
- `DatabaseSync dataset '<name>' is excluded from synchronization`：配置了不支持同步的数据集；
- `DatabaseSync node Ed25519 public key: <hex>`：启动时打印本机身份公钥；`DatabaseSync pinned first-seen public key for node <id>: <hex>` 表示 TOFU 首次钉住。

常见问题：

| 现象 | 排查方向 |
| --- | --- |
| 节点之间始终不连接 | 检查 `Nodes` 地址/端口、TCP 放通、双方 `Secret` 是否一致、`NodeId` 是否重复 |
| 配置报错且同步未启动 | `validate()` 要求 `Secret` 至少 32 字节且通过熵校验、`Nodes` 包含本节点、端口非 0、选举超时下限不大于上限；节点数需为奇数 |
| 某表数据不收敛 | 确认该表已由 `TypedTable::open` 打开并登记；检查双方表版本与类型名是否一致；若有 schema mismatch 日志，先统一 schema 再重连 |
| 主服掉线后长时间无主 | 检查剩余存活节点数是否仍达到多数派；成员配置不一致会导致持续分票；若出现 `election state file is corrupt`，修复或删除损坏的 `election_state` 后重启 |
| 主服仍在线但被判定退位 | 检查心跳 ack 是否能在 `Election.LeaseTtlMs` 内覆盖多数派、网络延迟/分区与静态脊树连通性（父节点不可达时需等待备父/临时父建立连接） |
| 日志不断触发快照 | 某节点长期离线或追赶过慢，导致所需日志已被裁剪；属于预期自愈行为；若暂存频繁过期或 `repairThrottled` 上升，检查 `Repair` 限流与分页参数 |
| 摘要失配告警 | 出现同水位内容分歧，节点会自动请求区间或快照校准；若持续出现，检查磁盘完整性与是否有异常版本写入 |
| 玩家写入被 Fence 拒绝 | 检查 `PlayerFence.Mode`、是否处于多数派、`fences.txt` 当前 holder 与本地是否满足追平水位；`Quorum` 下无多数派时拒绝玩家写入属于预期行为 |
| `json:*` 数据不生效 | 确认所有节点的 `Datasets` 中都显式加入了对应的 `json:cdk` / `json:notice` / `json:script` / `json:playerdata`（默认不含），且 `DatabaseSync.Enabled` 已开启 |
| `playerdata` 远端数据未落盘 | 本机尚未记录该玩家的 `xuid → uuid` 映射；数据已安全暂存在 `json_sync.db`，玩家进服 `claimPlayer` 后会自动合并到 `player-<uuid>` 目录 |

## 9. 性能与容量预算（30 节点）

以下为当前实现的容量设计与预算参考，不是硬性吞吐承诺，实际值应以压测与 `diagnostics()` 为准。

| 项目 | 当前实现与预算 |
| --- | --- |
| 每节点稳态连接 | 静态 B 叉脊树，`1 父 + ≤5 子 = ≤6` 条（30 节点树高 2）；主父失效切换期间额外 1 条临时父边，失效旧连接尚未回收时最坏瞬时 ≤8 条 |
| 每节点线程 | `Transport.IoThreads = 2` 条 I/O 线程 + `Transport.WorkerThreads = 4` 条 worker 线程 + `AsioTransport` 1 条 accept/dial 内部线程；不随连接数、数据集数增长 |
| 批签名与验签 | 每条本地捕获 `ChangeSet`（通常一次提交事务，可含多行）生成 1 次 Ed25519 作者签名并写入 journal；每个 `OriginBatch`（≤128 叶）生成 1 次批头签名；中继与接收端每批验签 1 次，`PARTIAL` 批按叶验证 Merkle 证明 |
| 传输加密 | 每个 `Pack` 整包明文一次 XChaCha20-Poly1305（≤32 envelope 或 1 MiB）；控制消息、心跳与快照页按单帧每次一次 AEAD |
| 读库与转发 | 新批热路径不读库（封批时读 journal 一次并缓存批记录）；`RequestRange` 命中批缓存时只读 journal 与构造证明；转发不重签、不改写叶 |
| SQLite 提交 | 同一 `(dataset, origin)` 连续批次合并为一个事务（`applyBatchMany`）；同 pack 内不同 origin 分别提交事务 |
| 发送队列 | 每连接控制档 256 KiB（保留）、数据+快照档共享 `QueueBytes` 默认 4 MiB；控制档满断开重连，数据/快照档满丢帧并由向量、重试或快照分页恢复，不在调用线程阻塞等待 |
| 快照内存 | 提供方 `mSnapshotOut` 仅保留同数据集最近一次物化页（每请求总字节 ≤`SnapshotStageBytes` 默认 64 MiB）；接收方最多 `MaxInboundSnapshots = 2` 个进行中快照且各自暂存 ≤64 MiB，页暂存在内存中 |
| 内存上界 | 每连接队列 ≤4 MiB（控制档另计 256 KiB）；单帧 ≤`MaxFrameBytes`（8 MiB）；单包明文 ≤`PackBytes`（1 MiB）；pending 每 origin 512 条；批缓存 512 条（每 key 64 条）；已见 pack 去重 1024 条；延迟等待公钥 64 条；快照页 ≤16384 页 |

同机房内网、30 节点、树高 2 时，数据流经每节点最多按扇出约 5 条边放大，而不是 29 条直连；每批一次 Ed25519 验签配合少量 BLAKE2b/AEAD 运算，SQLite 批提交与每数据集单写者通常是首要瓶颈。设计目标为小变更端到端传播 p50 < 10ms、p99 < 50ms（需以实际压测确认），可用 `Diagnostics` 与 `SandboxScaleTest`/`SandboxRecorderTest` 建立基线。

## 10. 设计取舍、已知风险与限制

- **拓扑根热点**：脊树根固定为 `NodeId` 最小的成员，承担比叶节点更高的转发带宽；扇出 5 下 30 节点树高为 2，流量放大受扇出约束，若根节点容量不足需要从成员编号或 `Spine.Fanout` 规划，不支持运行期动态改树或动态成员变更。
- **树连通性与分区**：静态树只维护父/子连接，根隔离时兄弟节点依赖备父候选拨号与临时父边恢复连通；在主父 socket 尚未超时断开前备父可能尚未建立，可能造成心跳 ack 不足而触发主服退位，这是租约安全取舍（无法确认多数派时宁可退位）。
- **控制面依赖主服**：心跳水位聚合、裁剪建议与玩家 Fence 依赖主服；主服故障期间这些控制流程暂停，数据面本地写入与泛洪继续，选主完成后恢复。
- **快照仅由 origin 提供**：签名 manifest 与页只能来自 `origin` 节点本身，其他节点不缓存或代签快照；`origin` 永久离线时其名下历史单元格无法自动恢复，只能恢复该节点或线下重建。
- **批窗口与大小限制**：`BatchWindowMs` 默认 2ms 增加少量延迟以换取批大小；单个 `ChangeSet` 必须能放入 `PackBytes` 预算（捕获层拒绝超过 `packBytes - 512` 的本地变更并回滚），超大值需要业务拆分或调大上限。
- **本地捕获签名开销**：为兼容 journal 补发与旧 `ChangeBatch` 路径，捕获时仍为每条 `ChangeSet` 生成 Ed25519 签名；批头签名是额外的每批认证开销，当前没有关闭单条签名的配置项。
- **SQLite 单写者**：批提交与批量绑定降低常数开销，但每个数据集仍受 SQLite 单写者与磁盘持久性限制；`ConnectionPool` 采用 WAL、`synchronous=NORMAL`、`busy_timeout` 与预编译语句，`Transport.DurableWrites` 仅做配置映射，不改变连接池持久性策略。
- **schema 严格匹配**：连接交换 `SchemaList` 后同名表指纹不一致时，该数据集在该连接上被加入 `blockedDatasets` 并拒绝后续帧；升级表结构需统一各节点版本并重连。
- **Fence 侵入写入路径**：`Quorum` 模式要求业务接受无多数派时玩家写入失败回滚，旧 holder 分区期间已产生的本地业务副作用无法自动撤销；`BestEffort` 不保证分区安全。Fence 状态保存在本地 `fences.txt`，Fence 消息未附加独立 Ed25519 签名，依赖已认证连接、来源身份校验与可信成员边界。
- **摘要与裁剪依赖传输可达性**：摘要只在已连接邻居之间交换；长期孤立节点重连后通过 `Vectors`、摘要与快照追平，期间本地 floor 可能已推进而触发快照。
- **协议兼容面**：当前只有单一协议栈（握手 v3）；`TreeUpdate`/`LeaseRequest`/`LeaseGrant`/`Redirect`/旧 `Snapshot*` 等枚举不再参与实际流程，升级需集群整体同步升级。

## 11. 测试与确定性沙箱

### 11.1 测试文件与覆盖矩阵

`tests/common/data/sync/` 下的单元、协议与集群测试：

| 文件 | 主要覆盖 |
| --- | --- |
| `SyncStorageTest.cpp` | `SyncCryptoTest`（SHA-256/HMAC-SHA256/ChaCha20 标准向量）；`SyncProtocolTest`（`ChangeSet`/`SyncMessage` 编解码往返、`SecureSession` 篡改与重放拒绝）；`SyncStorageTest`（嵌套事务合并/回滚丢弃、双库日志收敛与玩家认领、TimeFold 绝对值捕获与应用、压缩 floor 与 journal 区间推进、分页快照与整表一致、版本表 GC 与过期写入护栏、批量版本预载（普通表与 TimeFold 表）、`LocalOnly`/`SingleWriter`/`KeyOwner` 策略与 `explainRow`、指标与 `diagnostics()` 文本、配置校验、两节点两数据集收敛与 `start/stop` 线程回收） |
| `SyncSecurityTest.cpp` | 协议安全路径（握手 v3）：HKDF-SHA256 RFC 5869 向量、Ed25519 身份持久化与篡改拒绝、X25519 ECDH 与 PSK/签名绑定（`authProof`、响应方/发起方签名载荷、旧版本拒绝）、`SecureSession` 密文隐藏类型/篡改/重放/跨 Rekey、TOFU 首次钉住与重启锁定、ChangeSet 数据集签名绑定与篡改检测、快照水位证明与 `VoteProof(term,candidate)` 证明 |
| `SyncFuzzTest.cpp` | 6 组确定性模糊测试：握手编解码变异、`SyncMessage`/明文帧 mutation 与重编码、ChangeSet/schema 编解码变异、`BatchEnvelope`/`Pack` 破坏拒绝、`SecureSession` 篡改/截断/重放、Snapshot manifest 与 Merkle proof 篡改拒绝 |
| `JsonSyncTest.cpp` | JSON 同步：本地 diff 与 journal 裁剪、CDK `player`/`player_xuid` 并发集合合并与幂等、坏行跳过不阻塞 `seq`、journal 与快照一致、按 origin 过滤快照与行版本归属、分页快照与整页一致、`playerdata` 暂存认领与回退键迁移 |
| `SyncConfigTest.cpp` | 默认值与文档一致、启用校验、JSON 诊断格式、快照入站限流边界、重复 NodeId、端口推导与缺失本机补全、不可推导端口、低熵 Secret、Transport/Repair 边界、未知与合法表策略 |
| `SyncDiagnosticsTest.cpp` | `Text`/`Json` 字段完整性、数据集向量输出、JSON 转义与往返解析、空向量省略 |
| `SyncRateLimiterTest.cpp` | 令牌桶无限/零字节/突发/补充/一秒容量上限/超预算页需满桶/时钟回退/重配重置 |
| `SyncOwnershipTest.cpp` | `ownershipScore` 确定性、节点敏感、`selectRowOwner` 与节点顺序无关、键分布、无可用节点回退 |
| `SyncLoopbackTest.cpp` | 真实 asio 传输下两个独立 `SyncRuntime` 收敛 |
| `SyncStorageTest.cpp` / `SyncSecurityTest.cpp` 等 | 见上表 |

`tests/common/data/sync/cluster/` 下基于确定性沙箱的集群用例：

| 文件 | 主要覆盖 |
| --- | --- |
| `SandboxSmokeTest.cpp` | 两节点收敛与传播、同 seed 事件哈希一致、三节点发现/传播/重启保留数据 |
| `SandboxDeterminismTest.cpp` | 相同 seed 重放得到相同事件哈希与状态向量；不同 seed 仍收敛 |
| `SandboxElectionTest.cpp` | 重启旧主服学习新 term、孤立主服重连后退位并切换、无多数派分票直到恢复、少数派无法形成第二主服、孤立 Follower PreVote 不抬高 term、主服失去多数派 ack 后在分区中退位并记录日志、单节点自选、损坏选举状态阻断选举、重启节点保留持久化 term |
| `SandboxFailoverTest.cpp` | 停止主服后选出新主并恢复写入、重启节点追平离线期间写入 |
| `SandboxFaultTest.cpp` | 分区恢复双侧收敛、丢包/延迟/乱序/重复下仍收敛 |
| `SandboxConvergenceTest.cpp` | 五节点并发写入按 LWW 收敛、`KeyOwner` 拒绝非归属写入并接受归属写入 |
| `SandboxOwnershipTest.cpp` | 离线归属节点拒绝写入并保持行归属 |
| `SandboxSnapshotTest.cpp` | 落后节点安装快照与入站限流、快照中断重启续传、提供方中途消失后恢复、多数据集多 origin 限流调整、裁剪后空快照推进水位、manifest/页证明拒绝篡改与伪造 |
| `SandboxSecurityTest.cpp` | 错误 PSK、TOFU 公钥失配、交换身份文件、握手签名损坏后重试、握手停滞超时重试、重放握手帧、注入垃圾帧断链恢复、应用帧篡改拒绝与恢复 |
| `SandboxTransportTest.cpp` | 分片读与跨 chunk 组帧、背压返回 0 与恢复、写一半断链、拨号失败报告与重试、分片写+背压收敛、截断帧恢复、对端延迟启动时拨号重试 |
| `SandboxRecorderTest.cpp` | 记录器生成可重放脚本；50 个 seed 随机工作负载（写入/推进/节点启停/故障注入）无分叉收敛 |
| `SandboxScaleTest.cpp` | 5/10/20/30 节点虚拟时间预算与消息数预算收敛（10/20/30 命名含 `Slow`，默认随全量套件执行，可用 `--gtest_filter=-*Slow*` 跳过） |

按 [测试指南](./testing.md) 以 debug 模式构建服务端目标后，测试会随服务器启动自动运行：

```bash
xmake f -m debug --target_type=server -y
xmake -y
```

### 11.2 沙箱架构

`tests/common/data/sync/sandbox/` 提供单进程确定性同步集群沙箱，`tests/common/data/sync/cluster/` 存放集群用例。沙箱在单个测试进程里构造 N 个真实 `SyncRuntime` 节点，同时把时间、随机、网络与执行器从生产实现中剥离，使故障与收敛过程可在虚拟时间内确定性重放；沙箱不是协议模拟，节点执行真实生产同步代码：

- 每个节点是独立 `SyncRuntime`，拥有独立数据目录、各数据集 SQLite 文件、`IdentityStore`、`SyncSourceRegistry` 与日志出口；传输层仍走真实帧编解码、握手、Ed25519/X25519 与 AEAD 会话加密。
- 节点依赖通过 `SyncNodeDeps` 注入：虚拟时钟、确定性随机、沙箱执行器、内存传输与沙箱日志；`SandboxScheduler` 运行在测试线程上，节点逻辑在 fiber 中执行。
- 主要组件：

| 文件 | 职责 |
| --- | --- |
| `SandboxFiber.{h,cpp}` | 有栈 fiber：Windows 使用 Fiber API，POSIX 使用 `ucontext`，栈大小 128 KiB |
| `SandboxScheduler.{h,cpp}` | 就绪队列、统一事件优先队列、虚拟时钟、任务与事件记录、严格模式、`runFor` |
| `SandboxClock.{h,cpp}` | 实现 `ISyncClock`，`sleepUntil` 阻塞当前 fiber，`wakeAll` 唤醒全部 sleeper |
| `SandboxRandom.{h,cpp}` | 实现 `ISyncRandom`，xoshiro256** + splitmix64 播种，全沙箱共用一条随机流 |
| `SandboxExecutor.{h,cpp}` | 实现 `ISyncExecutor`，每次 `postWorker`/`postIo`/定时器回调生成一个 fiber 任务 |
| `SandboxNetwork.{h,cpp}` | 端口监听表、内存连接对、`SandboxSocket`/`SandboxTransport` 与故障策略 |
| `SandboxLog.{h,cpp}` | 实现 `ISyncLogSink`，按节点分桶收集日志（`sandbox.logs()` 可读取） |
| `Sandbox.{h,cpp}` | 面向测试的集群门面：节点创建、启停、多数据集写入读取、收敛判定、事件哈希 |
| `SandboxRecorder.{h,cpp}` | 记录操作序列并输出可重放的 C++ 用例脚本 |
| `SandboxSupport.h` | 固定密钥、数据集常量、节点配置生成、临时目录前缀 |

节点配置默认固定为：`enabled = true`、`nodeId = 1..N`、固定 64 位十六进制 PSK、`nodes` 列出全部节点、`datasets = {"data:test"}`（可通过 `SandboxOptions::datasets` 扩展多数据集）、`bindAddress = "127.0.0.1"`、端口为沙箱实例分配的基础端口加节点号。每个节点目录包含各数据集的 SQLite 文件、`sync/identity.db`、`sync/node_identity.key`、`sync/trusted_nodes.json`，运行时按需生成 `election_state`、`fences.txt` 与 `sync/json_sync.db`。身份在沙箱启动阶段通过 `SandboxRandom` 生成并落盘，重启节点复用同一目录、身份与持久化状态。

生产路径不变：默认 `SyncRuntime()` 使用 `defaultSyncNodeDeps()`，仍是真实时钟、真实 libsodium 随机、真实 asio 执行器与传输；`SyncRuntime::getInstance()` 保留，`DatabaseSyncDriver` 与既有测试仍走默认实例。

### 11.3 调度与确定性规则

沙箱采用单测试线程 + 每任务一个有栈 fiber，不使用 OS 线程模拟节点：

1. 就绪队列按 `wakeSequence` 升序 FIFO 出队；每次放行一个 fiber，运行到它主动阻塞或结束。
2. 当前 fiber 调用阻塞点后进入阻塞并让出；沙箱内所有时间相关等待都落到虚拟时钟。
3. 就绪队列为空时虚拟时钟推进到下一个事件时间；定时器、消息投递与 sleep 到期共用按 `(timeMs, sequence)` 排序的优先队列。
4. `runFor(ms)` 推进虚拟时间直到目标或没有待处理项，不读取真实时钟、不调用 `sleep_for`。
5. 沙箱内所有随机都来自同一个 `SandboxRandom` 流，事件顺序与随机消耗顺序由调度器固定。
6. 严格模式（默认开启）：`SandboxClock`、`SandboxSocket`、`SandboxExecutor`、`SandboxRandom` 在非调度任务上下文调用时直接判定测试失败，用于抓出漏掉的阻塞点或真实时间依赖。
7. 单次 `runFor` 的操作数设有 5,000,000 上限，超限立即报错而不是卡死。

事件记录器按 `(timeMs, nodeId, eventType, key)` 记录节点启停、数据写入、网络收发/丢包/重复/乱序/拨号/重置等状态变化；`Sandbox::eventLogHash()` 对这些事件做 FNV-1a 64 位哈希，相同 seed 与操作序列必须得到相同哈希。

### 11.4 内存网络与故障注入 API

`SandboxNetwork` 以 `(address, port)` 维护监听端点，`bindAddress` 统一为 `127.0.0.1`，端口从 25000 起按沙箱实例递增分配。`dial` 匹配端点时创建一对 `SandboxSocket`：每个方向维护独立 `deque<Chunk>`，`writeSome` 接收全部字节并生成带 `readyAtMs` 的 chunk，`readSome` 只读取 `readyAtMs <= now` 的队首字节，无数据返回 `0`（would-block），关闭返回 `-1`；`close` 把对端标记关闭，对端排空已到达数据后读到 `-1`。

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
| `setDialFailureDelayMs(ms)` | 拨号失败回调延迟，用于模拟连接超时 |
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

### 11.5 编写新用例与重放脚本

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

- `start()` / `startNode(id)` / `stopNode(id)` / `restartNode(id)`：启动全部节点、单节点加入、停止与原地重启；数据目录、身份与持久化状态保留。
- `runFor(ms)`：推进虚拟时间并调度所有任务，直到到达目标时间或无待处理项。
- `converged()` / `waitConverged(maxMs)`：判断/推进到所有节点数据与已应用向量一致。
- `upsert(id, table, key, field, value)` / `read(id, table, key, field)`：通过节点自己的 `BlockStore`、表 schema 与捕获路径执行本地写入与读取；表 schema 会在所有节点上同步创建。
- `upsertIn(id, dataset, table, key, field, value)` / `readIn(...)`：多数据集版本的写入与读取。
- `trimJournal(id, dataset, origin, upTo)`：裁剪指定节点数据集日志并推进 floor，用于触发快照场景。
- `runtime(id)`：直接访问节点 `SyncRuntime`，用于设置表策略、读取指标或检查诊断信息。
- `network()` / `scheduler()` / `logs()`：访问故障注入网络、调度器与按节点收集的日志。
- `nodeDir(id)` / `port(id)`：获取节点数据目录与监听端口，用于准备 trust store、损坏 `election_state` 或构造测试侧原始连接。
- `messageCount()`：统计已记录的 `net.send` 事件数，用于规模用例消息预算断言。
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

### 11.6 规模测试、模糊测试与限制

规模用例按节点数矩阵运行（`SandboxScaleTest`）：5 节点常规用例与 10/20/30 节点 `Slow` 用例，断言连接与写入阶段的虚拟时间上限和 `net.send` 消息数上限。`Slow` 用例默认随全量套件执行；如需本地跳过慢速组可使用 `--gtest_filter=-*Slow*`。

协议与帧路径的确定性模糊测试位于 `tests/common/data/sync/SyncFuzzTest.cpp`，覆盖握手、`SyncMessage`、变更集与表结构、批处理与 pack 的编解码变异，`SecureSession` 的篡改 / 截断 / 重放帧拒绝，以及快照 manifest 签名与 Merkle proof 校验；所有轮数为源码固定常量，不读取环境变量。

编写测试注意事项：

- 测试辅助函数与类型需要使用全局唯一命名（推荐带测试文件或 `sandbox_*` 前缀），不要依赖匿名命名空间，以适配 `c++.unity_build` 的合并翻译单元。
- 不要在测试线程直接调用节点的虚拟时钟、随机、socket 或执行器；需要访问节点运行时状态时通过 `Sandbox` 门面或 `scheduler().runInline(nodeId, fn)`。
- 写入与读取都在锁内同步执行 SQLite；不要在 fiber 中执行真实阻塞等待，统一使用 `runFor` 推进虚拟时间。
- 新用例尽量控制虚拟时间预算；大规模节点用例按 `Slow` 命名并保留在默认矩阵中，本地快速迭代时用 gtest filter 跳过。

沙箱限制：

- 仅支持单进程单测试线程，不提供多进程节点、独立节点可执行文件或额外 xmake target。
- SQLite 与文件系统操作在任务内同步执行，调度器不会在 SQLite 调用中途抢占 fiber；确定性依赖生产代码不把真实阻塞等待带入同步 API。
- 节点快照入站/出站状态与部分内存会话保存在内存中；节点重启会丢弃未完成的快照会话并重新协商，已落盘的业务数据、日志、身份与 `election_state` 保留。
- 真实 asio 传输的线程数由生产 `defaultSyncNodeDeps()` 与 `AsioExecutor`/`AsioTransport` 决定；沙箱本身不启动额外线程。
- 严格模式会拒绝在调度任务之外调用沙箱时钟、随机、socket 或执行器，测试侧必须通过 `Sandbox` 门面调用节点操作。
