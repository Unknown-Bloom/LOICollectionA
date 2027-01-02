# 数据库多服同步

> [!NOTE]
> 本文描述 LOICollectionA 1.19.0 引入的数据库多服同步（`DatabaseSync`）。当前版本支持基于 `BlockStore` 的 SQLite 数据集，以及基于 `JsonStorage` 的四个 JSON 数据集（`json:cdk`、`json:notice`、`json:script`、`json:playerdata`）。

`DatabaseSync` 把多台服务器的数据库组织成一个**无中心写入、最终一致**的集群：每个节点都能本地直接读写，控制面通过完整 Raft 风格选主产生主服，数据面沿动态构建的树逐层分发逻辑变更。它融合了三类成熟技术的精简部分：

- **控制面**：预投票（PreVote）、任期、随机选举超时、持久化 `term`/`votedFor`、多数派投票、心跳租约与法定人数确认、主服重定向（完整 Raft 风格选主）；
- **数据面**：主服为树根、节点按父子关系逐级转发（分层树形广播）；
- **存储层**：混合逻辑时钟 + 单元格级 LWW + 删除墓碑（CRDT 的最小集）。

## 1. 设计目标与边界

| 目标 | 实现方式 |
| --- | --- |
| 任意节点可写 | 本地事务直接提交，不等待选主或网络确认 |
| 网络分区后收敛 | 每节点独立记录变更日志，重连后按向量缺口补发或走快照 |
| 不复制物理 SQL | 只同步“表名 + 规范行键 + 列值”的逻辑行，本地重新物化为块模型与 side 表 |
| 跨服玩家身份一致 | 以正版 `xuid` 为规范身份，`uuid` 仅作本地映射 |
| 安全传输 | libsodium 密码套件：Ed25519 双向签名认证 + 临时 X25519 ECDHE 前向保密 + HKDF-SHA256（混合 PSK）+ XChaCha20-Poly1305 AEAD，首次连接公钥钉住（TOFU / Pinning）、防重放与自动密钥轮换 |
| 低侵入 | 业务模块继续使用 `TypedTable` / `TimeFold`，同步由存储层自动捕获 |

边界说明：

- `behaviorevent` 数据集不参与同步（事件日志数据量大且强本地性），配置中会被忽略并记录警告；
- JSON 数据集需使用 `json:` 前缀并显式加入 `Datasets`（不在默认列表中），不支持的 `json:*` 名称会被跳过并记录警告；
- 成员列表是**静态配置**：每个节点都在 `Nodes` 中列出全部成员（包含自己），不支持运行期动态扩缩容；
- 同步是异步、最终一致的：本地写入立即生效，其他节点在收到变更后收敛，不提供跨服线性一致读；
- **全量复制、不做分片**：每个数据集完整复制到集群，所有节点共享同一份逻辑数据；不提供按玩家或行的分片路由，玩家租约与推送覆盖整个数据集，避免无读路由时数据不可见。

## 2. 架构总览

```txt
            控制面（Raft 风格选主）                     数据面（树形分发）
   +----------------------------------+        +------------------------------+
   |  预投票 / 任期 / 随机超时         |        |  主服（树根）                  |
   |  持久化 term·votedFor / 多数派投票 |        |    ├─ 子服 A                  |
   |  心跳租约 / 法定人数确认 / Redirect |        |    │    └─ 孙服 A1             |
   +----------------------------------+        |    └─ 子服 B                  |
                   ↓                           |                              |
        选出唯一主服并广播心跳                    +------------------------------+
                                              任意节点写入 → 沿父链上行 / 沿子树下行
```

### 2.1 控制面：完整 Raft 风格选主

- 每个节点明确处于 `Follower`、`PreCandidate`、`Candidate` 或 `Leader` 角色；选举超时在 `ElectionTimeoutMinMs ~ ElectionTimeoutMaxMs` 之间随机取值。
- **持久化状态**：`term` 与 `votedFor` 在变更前通过原子写落盘到运行数据目录的 `election_state`（`SyncCrypto::writeFileAtomic`），节点重启后先恢复该状态再参与选举。状态文件缺失视为初始状态；文件损坏时记录错误并拒绝发起选举、授予预投票/选票与接受更高任期，不会静默重置为 0。
- **预投票（PreVote）**：`Follower`/`Candidate`/`PreCandidate` 超时后进入 `PreCandidate`，以 `term + 1` 作为预期任期向全部成员发送 `PreVoteRequest`（携带候选者日志新旧键 `{最近观察到的最大 HLC, 最大已应用/本地 seq}` 与已应用向量），不会修改本地 `term`/`votedFor`，也不落盘。投票者仅在自身不是 `Leader`、且最近 `ElectionTimeoutMinMs` 内没有收到合法 Leader 心跳，同时预期任期大于本地任期、候选者日志键不落后于本地时，才返回携带 `(预期任期, 候选者)` Ed25519 签名的 `PreVoteResponse`；预投票不记录候选者投票记忆。获得多数派预投票后，候选者才以该预期任期发起真实选举（单节点集群可直接进入正式选举并当选）。
- **正式投票**：`Candidate` 持久化 `{term, votedFor = self}` 并附带自投票证明、日志键与已应用向量发送 `VoteRequest`；投票者校验身份、`nodeId == sourceNode`、候选者自投票证明与日志新旧，收到更高任期时先持久化新任期并退回 `Follower`；同一任期仅投一票，授予前持久化 `{term, candidate}` 并重置选举截止时间，赞成票返回带 `(term, candidate)` 签名的 `VoteResponse`。候选者仅在 `Candidate` 角色统计同任期且签名合法的赞成票，集齐多数派后成为 `Leader`，并把全部 `VoteProof` 附在心跳中广播。
- **心跳与租约**：`Leader` 周期性广播带法定人数投票证明的 `Heartbeat`；接收方校验 Leader 身份与证明，更高任期先持久化再退回 `Follower` 并接受新主，同任期 `Leader` 忽略外来心跳。`Leader` 在心跳 ack 去重节点数加自身达到多数派后刷新 `lastQuorumAt`；若超过 `Election.LeaseTtlMs` 仍未确认多数派，则记录 `stepped down ... (quorum lost)` 并退回 `Follower`。`isLeader()`、`leaderKnown()`、`leaderId()` 与 Fence 处理等入口都会即时检查租约是否过期。
- 非主服收到需要主服处理的控制请求时，返回 `Redirect(leaderId)` 指向当前主服；连接建立后双方交换 `Ready`、表结构与已应用向量。`Ready` 只做身份校验，不再改写任期或 Leader 信息，主服发现统一由带证明的 `Heartbeat` 完成。
- 建议把 `Nodes` 配置为奇数个投票节点，避免偶数节点在分区时无法形成多数派；运行时遇到偶数节点会打印警告。

### 2.2 数据面：静态脊树与泛洪批分发

数据面不再依赖主服动态下发 `TreeUpdate`，而是按 `Nodes` 中 `NodeId` 的排序构造固定 B 叉脊树（`Spine.Fanout`，默认扇出 5，30 节点树高 2）：

- 每个节点在 `SyncTopology` 中确定唯一父节点、子节点与备父候选；稳态只维持到父与子节点的连接，单节点连接数 ≤ `Fanout + 1`；
- 本地提交的变更由 worker 封成 `OriginBatch`（最多 128 叶/256 KiB，Merkle 根 + 批头 Ed25519 签名），再装入 `Pack`（整包 XChaCha20-Poly1305 AEAD）沿树边泛洪转发；
- 控制面消息（选主、心跳、Fence、摘要）与逐跳单播（`RequestRange`、`SpineAttach`、快照分页请求）按静态树计算下一跳；泛洪按 `(source, msgId)` 做 TTL 与 LRU 去重，父节点不可用时通过备父或临时父恢复连通；
- 周期性与邻居交换 `Vectors`，发现缺口后用 `RequestRange` 或按 origin 的签名快照（`SnapshotManifest` + 分页 `SnapshotPage`）补齐；摘要不一致时触发差异修复。

### 2.3 冲突与收敛

- 每个数据集独立维护变更日志，`(origin, seq)` 全局唯一标识一条 `ChangeSet`；`seq` 按来源严格递增。
- 应用端只接受 `seq == applied + 1` 的变更，重复或过期的 `seq` 直接幂等忽略；超前到达的变更暂存，并向对端请求缺失区间。
- 整个 `ChangeSet` 在一个本地 SQLite 事务中原子应用，不会出现“应用了一半”的中间态。

### 2.4 内部模块、锁层级与 asio 事件驱动

`SyncService.cpp` 仅保留 `SyncService` 门面、`Impl` 组合根与 `start`/`stop`，内部实现拆分在 `src/LOICollectionA/data/sync/internal/`（私有头，不进入公共 include）：

| 文件 | 职责 |
| --- | --- |
| `SyncService.cpp` | 门面、组合根、身份/信任库加载与启动停止 |
| `SyncCore.{h,cpp}` | 运行时上下文、配置、`SpineTopology`、`FloodDedup`、worker 线程池与 I/O 线程 |
| `SyncTopology.{h,cpp}` | 静态 B 叉脊树：父/子/邻居/备父/下一跳与最大跳数计算 |
| `SyncFrame.{h,cpp}` | 帧封装、`Connection`（`asio::strand`、三档优先级发送队列、写定时器、会话加解密） |
| `SyncLink.{h,cpp}` | 异步 accept/connect、握手、连接表、泛洪/逐跳路由/回复、发送队列与读截止定时器 |
| `SyncControl.{h,cpp}` | 完整 Raft 风格选主（PreVote、持久化 `term`/`votedFor`、日志新旧比较、心跳租约与法定人数确认、主服退位）、心跳聚合、裁剪建议、玩家 Fence 的 prepare/promise/grant 协调与持久化 |
| `SyncData.{h,cpp}` | `Pack` 验签、按 `(dataset, origin)` 顺序批应用、Merkle 批缓存、向量/缺口请求、快照物化与分页安装、摘要修复、日志裁剪 |

**并发模型**：`io_context` 上运行固定数量的 I/O 线程（`Transport.IoThreads`），每个连接拥有独立 `asio::strand` 串行化读写与回调；验签、批应用、快照落盘等阻塞工作提交到 `asio::thread_pool`（`Transport.WorkerThreads`）。控制面消息在 I/O 线程直接分发，数据面 `Pack` 与快照页在 worker 上处理。每个数据集有独立的串行应用锁（`SyncData::stripeFor`），同一数据集的批应用串行提交。

**锁与 IO 约束**：连接发送队列在 `Connection::sendMutex` 下维护控制档（保留 256 KiB）、数据档与快照档，数据档与快照档共享 `Transport.QueueBytes` 上限；写操作由 `Connection::writeTimer` 按 `Transport.WriteStallMs` 监控停滞，读操作由绝对截止定时器按 `Transport.FrameDeadlineMs` 控制。持有数据集串行锁期间不获取连接锁，不发网络消息；发送、标记 dirty 均在释放锁后执行。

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
- 冲突粒度是**单元格**：`_sync_cells(table, key, col)` 记录最近一次写入的版本 `CellVersion{wall, logic, node}`，比较规则为 `wall → logic → node` 字典序，较大者胜出。
- 删除以 `col = -1` 的墓碑记录，后续更新的单元格版本高于墓碑时行会重新出现；`Clear` 按表的清表版本处理。
- 由于按单元格独立比较，不同服务器修改同一行的不同列可以合并保留，而不是整行互相覆盖。

### 3.3 顺序、幂等与去重

- `_sync_journal(origin, seq, hlc_wall, hlc_logic, payload)` 保存原始编码的 `ChangeSet`，既是补发来源，也是新节点追赶的依据。
- `_sync_applied(origin, seq)` 记录每个来源已应用到的最大连续序号；`seq <= applied` 的变更直接丢弃，因此重复投递、重连重发都是幂等的。
- 数据面按来源串行应用；应用完成后节点才会把它转发给子节点，避免乱序扩散。
- **变更集作者签名**：每个 `ChangeSet` 携带 64 字节 Ed25519 签名，签名载荷为域分离标签 + 数据集名 + `origin`/`seq`/HLC + 全部行（含单元格、行级 origin/HLC 与逐格 `CellVersion`）。本节点写入前用 `SyncRuntime` 身份签名，中继节点原样转发签名；接收端按 `ChangeSet.origin` 查询已钉住公钥验签，签名缺失、失配或公钥未就绪一律丢弃。因此 `origin` 既无法被其他节点冒用，签名也无法跨数据集重放。

### 3.4 快照与日志裁剪

- 节点落后太多、所需区间已被裁剪时，按缺口 `origin` 找到对应节点的直连连接，仅向该节点发送 `SnapshotRequest`（`origin` 指明请求的 origin），该节点以 `SnapshotBegin → SnapshotChunk → SnapshotEnd` 分块发送**仅属于自己 `origin`** 的当前单元格；快照行同样按单元格 LWW 合并，应用幂等。离线 origin 的缺口等其上线后再补齐。
- **分页快照与流式发送**：`ISyncSource` 通过 `snapshotPage(dataset, onlyOrigin, afterKey, limit)` 以 keyset 游标 `(table, key)` 分页导出快照，按表名与行键升序稳定返回该 `origin` 的存活行与墓碑（SQLite 与 JSON 行为一致，`nextKey` 对调用方不透明），返回空页或不足一页即结束；`handleSnapshotRequest` 逐页拉取并按 `SnapshotChunk` 的行数/字节预算切分后立即发送，内存占用为 O(page)。SQLite 按本页存活行键批量读取版本，墓碑与存活行在同一 `key` 序内归并去重，不重复不遗漏。
- **快照会话状态机与来源归属**：接收方仅在已主动向缺口 `origin` 节点发出 `SnapshotRequest`（`origin` 必须等于对端身份）后接受 `SnapshotBegin`，并用随机令牌绑定本次会话；后续 `SnapshotChunk` 与 `SnapshotEnd` 必须携带同一令牌、同一 `origin` 且处于接收态，未请求、令牌/来源不符或重复结束的快照帧一律拒收并限频告警。快照块内 `ChangeSet.origin`、行级 `origin`、每个单元格的 `CellVersion.node` 都必须等于提供快照的对端节点 `conn->nodeId`；Upsert 行的 `versions` 数量必须与 `cells` 一致，删除行不得携带单元格或版本，HLC 不得超前于本地窗口；`SnapshotEnd` 的 `applied` 仅接受 `origin` 等于对端身份的项，且每一项都必须附带对应 `origin` 的签名 `ChangeSet`（同数据集、`origin`、`seq`）作为水位证明，才会在会话结束时原子写入水位；无法出示证明的水位项被忽略并限频告警。会话 30 秒无进展自动失效，允许重新请求。
- **快照块签名与自身 origin 限定**：每个 `SnapshotChunk` 的 `ChangeSet` 由快照提供方按其节点身份私钥签名（域分离载荷含数据集名、`origin`、HLC 与全部行），接收方用 `conn->nodeId` 的钉住公钥逐块验签；未签名、签名不符或公钥未钉住的块整块拒收并限频告警。每个节点只为其自身 `origin` 导出快照（`SnapshotRequest.origin` 不等于自身身份直接拒绝），因此哪怕恶意节点用自己的合法私钥签发快照块，接收方也会因单元格/行的 `origin`、`CellVersion.node` 不属于提供方而整块拒收，无法在快照中伪造其他 `origin` 的单元格或行内容。
- **快照水位证明**：`SnapshotEnd.changeSets` 携带提供方自身 `origin` 的水位证明（由该 `origin` 私钥签发的签名 `ChangeSet`），接收方用该 `origin` 的钉住公钥验签，且允许证明 `seq` 小于等于 `applied` 声称的水位（只有 floor 没有实体日志条目时 `seq` 取 floor 值、`rows` 为空），通过后仅把水位推进到被签名证明覆盖的 `seq`（不将空证明写入本地日志，避免它被当作普通变更转发而让其他节点跳过快照数据）；`applied` 中 `origin` 不等于对端身份的项直接忽略。提供方不再读取日志条目或伪造 checkpoint，水位证明只来源于 `_sync_compaction` 中本节点 `origin` 的 floor 与本地已应用序号的较大值；未落盘 floor 时不会凭空签发证明。提供方无法伪造其他 `origin` 的签名，因此单个恶意节点不能借 `SnapshotEnd` 永久压制其他来源的增量与水位。
- **压缩水位（floor）**：每个数据集在 `_sync_compaction(origin, seq, wall, logic)`（JSON 数据集为 `js_state` 中 `floor:<origin>` 元数据键）持久化每个 `origin` 的水位，语义为该 `origin` 所有 `seq <= floor.seq` 的日志条目已被删除，其影响由当前业务表状态与保留的版本/墓碑代表。floor 只在裁剪时写入，且与删除日志处于同一事务；floor 的 `(wall, logic)` 取自被删日志中序号最大的条目。
- **日志裁剪**：主服周期性执行裁剪，对每个 `origin` 计算安全水位 `safe` 为本地与所有参与节点已应用序号的最小值。只有在线节点或离线但仍处于 `Journal.OfflineGraceMinutes` 宽限期内的节点参与 `safe` 计算（在线或宽限期内但尚未上报的节点按 0 处理）；超过宽限期的离线节点不阻塞裁剪并记录落后状态，`OfflineGraceMinutes = 0` 表示离线节点永久阻塞裁剪。裁剪目标取以下两者的较大值：`wall` 早于 `now - Journal.RetentionHours` 的条目中可裁部分（不超过 `safe`）；或某 `origin` 日志条数超过 `Journal.MaxEntries` 时强制保留最新 `MaxEntries` 条（不受离线节点约束，溢出部分由快照兜底）。裁剪只删除 `seq <= target` 的日志并推进 floor，不再保留最新一条日志作为锚点。
- **版本表 GC 与守卫**：`retentionHlc = min(所有已出现 origin 的 floor (wall, logic))`；只要存在任何已知 `origin` 没有 floor，本轮就不做 GC（保守）。保留当前存活行每个列的版本行，以及仍参与 LWW 判定的墓碑；可回收的是 `(tbl,key)` 在当前业务表中已不存在（或该列已不在表结构）且其 `(wall,logic) <= retentionHlc` 的 `_sync_cells` 行。应用远端写入时若本地查不到该 cell 的版本记录且 incoming `(wall,logic) < retentionHlc`，视为已压缩墓碑上的过期写入丢弃并计入 `staleRejected`。
- **应用批量版本预载**：`applyChangeSet` 先按表收集批次内所有行键，通过 `SyncJournal::readCellVersionsBatch`（固定 500 个占位符的 `IN` 查询，分批读取）一次性预载版本，再逐行在内存中判定 LWW 与过期写入护栏，`_sync_cells` 仍逐格写回；同一批次内同表多行（含同键重复行与 TimeFold 行）共享并在写回后更新内存版本表，不再使用逐行版本查询。`_sync_cells` 建有 `(tbl, key)` 索引以支持批量版本读取与快照分页。
- **已裁剪区间的增量处理**：`Vectors` 携带每个 `origin` 的 `floorSeq`；`pushDelta` 或 `checkSnapshotNeed` 发现对端已应用序号低于 floor 时直接触发针对该 `origin` 的快照请求；`handleRequestRange` 对 `from <= floor.seq` 的请求返回缺口错误并重发 `Vectors`，让对端转为快照，不再静默返回空。

### 3.5 聚合表（TimeFold）

TimeFold 表以 `@timefold:<名称>` 登记到同步层，行键为分桶键。开启同步后：

- 原生的增量 SQL（`col = col + delta`）在捕获路径中改为“读当前值 → 写绝对值”，保证每个变更携带完整绝对值而不是相对增量；
- 远端应用直接以 LWW 写入该绝对值，多服并发累加不会因重复应用而放大；
- TimeFold 在 `open` 时自动登记 schema，无需业务模块额外处理。

### 3.6 可观测性与指标

`SyncRuntime` 维护进程内原子计数，`SyncRuntime::metrics()` 返回 `SyncMetrics` 快照：`applyRows`（应用并真正修改本地状态的行数）、`applySkipped`（因 LWW/墓碑版本落败而跳过的行数）、`staleRejected`（低于压缩保留水位被丢弃的行数，同时保留每数据集 `DatasetState::staleRejected`）、`policyRejected`（被表策略拒绝的远端行）、`journalTrimmed`（裁剪删除的日志条数）、`cellGcRows`（GC 移除的 `_sync_cells` 行）、`snapshotRowsSent` / `snapshotRowsReceived`（快照块收发行数）、`verifyFailures`（握手/变更集/快照签名或身份校验失败次数）、`rateLimited`（入口令牌桶、并发握手限制与快照请求节流命中次数）、`lastApplyLagMs`（最近一次接收远端 ChangeSet 时本地时间与 HLC wall 的正差值）、`lwwOverwrites`（远端单元格以不同节点更高版本覆盖本已有单元格的格数，用于观测 LWW 静默覆盖）、`snapshotBytesSent` / `snapshotBytesReceived`（快照页收发字节数）、`repairThrottled`（受 `Repair.MaxInboundSnapshotBytesPerSecond` 限流推迟的页请求轮次），以及 `datasets` 中每数据集的 `applied`（各来源已应用最大 seq 的本地最大值）、`floors`（有压缩水位来源数）、`journalEntries`（现存日志区间条数估算）、`cellRows`（`_sync_cells`/`js_cells` 当前行数），并附带 `appliedVector` / `floorVector` 供诊断输出。`SyncRuntime::diagnostics()` 按 `Diagnostics.Format` 输出单行文本（`Text`）或单行 JSON（`Json`），包含全部全局计数与每数据集向量、floor、日志条数、单元格数；`diagnosticsJson()` 始终返回 JSON，便于日志采集或外部指标抓取。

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
- **唯一键冲突胜出规则**：不同节点同时插入相同规范行键时不做业务合并，按逐单元格 LWW 裁决，版本 `(wall, logic, node)` 较大者胜出（`wall` 相同比 `logic`，再比 `node`）；唯一键/索引约束由业务层设计，冲突的失败结果可能在收敛后以胜出方为准。
- **策略适用场景**：`SingleWriter` 适合单一权威维护的全局配置开关或整表单写表；`KeyOwner` 适合按行共享、不可丢失更新的余额、库存、挂单、计数等可变状态；`LocalOnly` 适合本机缓存、日志、仅本服有效的状态；`Lww` 适合可交换的独立字段（玩家资料、公告、集合成员等）。策略只约束同步层，不替代业务事务与权限校验。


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
        "data:settings", "data:blacklist", "data:mute", "data:chat", "data:market", "data:statistics", "data:tpa"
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
| `Datasets` | 七个内置库 | 参与同步的数据集名称：内置 SQLite 数据集为 `data:<数据库文件名去掉 .db>`（如 `data:settings`，旧配置裸名 `settings` 会自动规范化），JSON 数据集填 `json:cdk` / `json:notice` / `json:script` / `json:playerdata`（需显式添加，不在默认列表中）；全量复制、不做分片 |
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
4. 首次启用前请备份 `data` 目录。节点各自已有的数据会在首次同步时通过日志或快照按单元格 LWW 合并，不会互相删除整个库。

### 5.1 JSON 数据集同步

四个 JSON 数据集复用同一套选主、树形分发、防回声、快照与水位协议（`ChangeSet` / `RowChange`），由 `JsonSyncSource`（`kind = "json"`）负责落盘与合并，状态保存在独立的 `data/sync/json_sync.db`（不修改原 JSON 文件结构、不加保留键）：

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
- **线程与异常安全**：握手工作线程登记在可回收队列中（完成标记 + `accept` 循环定期 `join` 回收），`stop()` 先等待活动计数归零，再回收并 `join` 全部工作线程后才销毁状态，不存在脱离管理的线程访问已释放对象；所有握手工作线程入口与连接读循环均有异常兜底，任何畸形输入或系统资源异常不会触发 `std::terminate` 崩溃服务端。数据帧解码按剩余字节预算校验行数、单元格数与消息向量长度，不会因伪造的计数前缀触发超大预分配。
- **数据面防护**：除帧序号严格连续（`seq == mRecvSeq + 1`）与 AEAD 标签校验外，远端变更 `origin` 必须是 `Nodes` 白名单成员且不允许本机自源回流；HLC 墙钟偏离本地物理时间超过 `MaxHlcSkewMs` 的批次直接拒收，防时钟投毒锁死全库；服务端对同一连接的 `SnapshotRequest` 按数据集做最小 2 秒节流，防止快照扫库放大攻击。仍建议在防火墙/安全组层面只放通集群节点的来源 IP。
- **长连接生命周期防护**：读帧时按 16 KiB 分块真实读取，每块施加 1.5 秒停滞超时（`kFrameStallMs`），只声明大帧却不发 body 的连接会被主动断开且不会预分配内存；写方向有 5 秒停滞超时，连接 60 秒未收到任何高层消息即被回收；所有告警经 5 秒窗口限频写入日志，避免攻击流量放大日志盘。

### 7.5 控制面身份绑定

- 直连单播消息（`msgId == 0`）的 `sourceNode` 必须等于该连接认证身份 `conn->nodeId`；`PreVoteRequest` / `PreVoteResponse` / `VoteRequest` / `VoteResponse` 的 `nodeId` 必须等于 `sourceNode` 且候选者/投票者不能是本机，`Heartbeat` 的 `nodeId` 与 `leaderId` 必须同时等于 `sourceNode` 且都在 `Nodes` 白名单内；多跳转发按树形转发保留原始 `sourceNode`，并依赖法定人数投票证明与可信节点边界。
- `TreeUpdate` 只接受 Leader 自身发出（`leaderId == nodeId == sourceNode`），且边集必须全部落在 `Nodes` 白名单内、无自环、无重复节点、能回溯到 Leader（无环）；非法树不会改写本机的父节点与子节点。
- **持久化选举状态与损坏阻断**：`term` 与 `votedFor` 原子落盘到运行数据目录的 `election_state`；每次升任期、授予选票前先完成持久化再更新内存与回复。文件损坏时记录错误日志并禁止发起选举、批准预投票/正式投票与接受更高任期，避免静默重置为 0 破坏 Raft 选举安全。
- **预投票边界**：`PreVoteRequest` 的预期任期为 `term + 1`，投票者不修改自身任期与投票状态、不落盘；仅在非 Leader、最近 `ElectionTimeoutMinMs` 内未收到合法 Leader 心跳、预期任期更高且候选者日志键不落后时才签名批准。因此长期分区或重启的落后节点无法通过反复预投票推高全体任期或打断健康主服，只有达到多数派预投票才会进入正式投票。
- **日志新旧比较**：`PreVoteRequest` / `VoteRequest` 携带 `{最近观察到的最大 HLC, 最大已应用/本地 seq}` 与已应用向量；多来源数据下按该全序键比较，候选者键不小于本地键才视为不落后，避免逐来源支配关系在本地写入场景死锁。
- `LeaseRequest` 的 `origin` 必须等于连接身份；快照与增量处理中任何依赖 `origin` 的判断都只认 `Nodes` 白名单内的节点。
- **选举凭证**：`VoteRequest` 必须携带候选者对 `(term, candidate = self)` 的自投票签名；`PreVoteResponse` 与 `VoteResponse` 的赞成票分别附带投票者对 `(预期任期, candidate)` / `(term, candidate)` 的 Ed25519 签名；候选者集齐多数派签名后，在 `Heartbeat` 中附带这些 `VoteProof`。接收方逐票校验投票者在 `Nodes` 白名单内、公钥已配置或钉住、签名绑定当前 `term` 与候选者/Leader 身份，并确认去重后的票数达到法定人数，否则拒收该控制消息并限频告警；仅持单个合法身份的节点无法跳过投票自封 Leader，也无法伪造合法心跳或投票。
- **租约与降级**：`Leader` 只有在心跳 ack 去重节点数加自身达到多数派后才刷新 `lastQuorumAt`，超过 `Election.LeaseTtlMs` 未确认即退位并记录 `stepped down ... (quorum lost)`；`Ready` 只校验身份，不再携带或改写 term/leader；`VoteResponse` 仅由 `Candidate` 处理，`Leader` 忽略未请求的 `VoteResponse`（即使携带更高任期），`Heartbeat` 则以合法法定人数投票证明为前提，更高任期先持久化再退回 `Follower` 并接受新主。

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

JSON 数据集不使用上述业务库内系统表，统一存放在 `data/sync/json_sync.db`：`js_cells`（槽位 LWW 版本与墓碑）、`js_journal`（逻辑变更日志）、`js_applied`（各来源水位）、`js_state`（HLC、基线标记与 `floor:<origin>` 压缩水位）。

关键日志：

- `DatabaseSync node <id> became leader at term <term>`：本节点当选主服；
- `DatabaseSync node <id> stepped down at term <term> (quorum lost)`：主服在租约期内未确认多数派心跳 ack，主动退位；
- `DatabaseSync election state file is corrupt`：选举状态文件损坏，节点拒绝发起选举或授票，需人工修复/清理 `election_state`；
- `DatabaseSync connected to node <id>`：与某节点建立安全连接；
- `DatabaseSync sending snapshot for dataset '<name>' to node <id>`：日志缺口过大，转为快照补发；
- `DatabaseSync has an even number of voters (...)`：投票节点为偶数，建议调整为奇数；
- `DatabaseSync dataset '<name>' is excluded from synchronization`：配置了不支持同步的数据集。

常见问题：

| 现象 | 排查方向 |
| --- | --- |
| 节点之间始终不连接 | 检查 `Nodes` 地址/端口、TCP 放通、双方 `Secret` 是否一致、`NodeId` 是否重复 |
| 配置报错且同步未启动 | `validate()` 要求 `Secret` 至少 32 字节、`Nodes` 包含本节点、端口非 0、选举超时下限不大于上限 |
| 某表数据不收敛 | 确认该表已由 `TypedTable::open` 打开并登记；检查双方表版本与类型名是否一致 |
| 主服掉线后长时间无主 | 检查剩余存活节点数是否仍达到多数派；成员配置不一致会导致持续分票 |
| 日志不断触发快照 | 某节点长期离线或追赶过慢，导致所需日志已被裁剪；属于预期自愈行为 |
| `json:*` 数据不生效 | 确认所有节点的 `Datasets` 中都显式加入了对应的 `json:cdk` / `json:notice` / `json:script` / `json:playerdata`（默认不含），且 `DatabaseSync.Enabled` 已开启 |
| `playerdata` 远端数据未落盘 | 本机尚未记录该玩家的 `xuid → uuid` 映射；数据已安全暂存在 `json_sync.db`，玩家进服 `claimPlayer` 后会自动合并到 `player-<uuid>` 目录 |

## 9. 测试

`tests/common/data/sync/SyncStorageTest.cpp` 覆盖同步核心路径：

- `SyncCryptoTest`：SHA-256、HMAC-SHA256、ChaCha20 标准向量；
- `SyncProtocolTest`：`ChangeSet` / `SyncMessage` 编解码往返，`SecureSession` 篡改帧拒绝与重放拒绝；
- `SyncStorageTest`：外层事务合并嵌套保存点与回滚丢弃、双库日志收敛与玩家认领、TimeFold 绝对值捕获与应用、压缩 floor 与日志区间推进、分页快照与整表结果一致、版本表 GC 与过期写入护栏、批量版本预载（普通表与 TimeFold 表）、`LocalOnly` 捕获过滤与远端拒绝、`SingleWriter` owner 判定/拒绝计数、`KeyOwner` 逐行归属判定/远端拒绝/本地写入回滚与 `explainRow` 版本/墓碑、指标与 `diagnostics()` 文本、配置校验（诊断与策略字段）、两节点两数据集日志双向收敛以及 `SyncRuntime::start()`/`stop()` 后调度线程可干净回收。

`tests/common/data/sync/SyncSecurityTest.cpp` 覆盖协议 v2 安全路径（握手 v3）：HKDF-SHA256 RFC 5869 官方向量、Ed25519 身份文件持久化与篡改拒绝、X25519 ECDH 与 PSK/签名绑定（含 `authProof` / 响应方签名载荷不依赖 `masterKey`、发起方 `pskProof` 绑定 `masterKey`、旧握手版本拒绝）、XChaCha20-Poly1305 `SecureSession` 密文隐藏类型、epoch/密文篡改拒绝不污染接收状态、跨 Rekey 连续通信、TOFU 首次钉住持久化与重启后公钥锁定，以及变更集签名的数据集绑定与单元格/序号/行级版本篡改检测。

`tests/common/data/sync/JsonSyncTest.cpp` 覆盖 JSON 同步路径：本地 diff 与日志裁剪、CDK `player` / `player_xuid` 并发并集与重复应用幂等、坏数据行跳过且不阻塞 `seq`、journal 同步后快照一致与水位单调推进、快照按 `origin` 过滤且行版本归属随行输出、分页快照与整页结果一致、`playerdata` 暂存认领与无 xuid 回退键迁移。

`tests/common/data/sync/SyncConfigTest.cpp`、`SyncDiagnosticsTest.cpp`、`SyncRateLimiterTest.cpp` 覆盖运维配置与诊断：`Diagnostics.Format` 枚举校验、`Repair.MaxInboundSnapshotBytesPerSecond` 范围校验、既有握手/传输/线程/快照/策略字段边界、文本与 JSON 诊断字段一致性、数据集名 JSON 转义、空向量省略，以及令牌桶的突发消费、按时间补充、一秒容量上限、超预算页放行规则与时钟回退处理。

按 [测试指南](./testing.md) 以 debug 模式构建服务端目标后，测试会随服务器启动自动运行：

```bash
xmake f -m debug --target_type=server -y
xmake -y
```
