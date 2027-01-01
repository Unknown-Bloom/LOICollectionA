# 数据库多服同步 Spine 方案（30 节点）

> [!NOTE]
> 本文是审核稿，描述对现有 `DatabaseSync` 的性能与安全同步升级方案，不改变当前已经发布的 v1 行为。文中“现状”均以仓库当前实现为准；实施顺序、配置默认值与待审核决策集中在文末。

## 0. 摘要

Spine 的目标是让同一套全量复制协议在 **30 个低延迟子服** 下仍然占用固定的连接、线程与密码学预算，同时不降低现有安全强度：

- **网络从全互联改为有界度数“脊图”**：静态成员构造一棵按节点 ID 排序的 B 叉树，每个节点只连接父节点与直接子节点；父节点失联时按确定性候选表临时接入同层兄弟。稳态每节点连接数 `父 1 + 子 ≤5 = 6`，切换时最多 8 条。
- **传输从每连接两线程改为事件循环**：一个 `asio::io_context` 承载全部 socket、定时器和发送队列，固定 2 条 I/O 线程和 2 条 worker 线程；所有网络发送非阻塞、分级限额，慢节点不会阻塞调度线程或本地捕获。
- **认证从每条一次 Ed25519 降为每批一次**：每个 `origin` 将连续 `ChangeSet` 组织成最多 128 条 / 256 KiB 的 `OriginBatch`，用域分离的 BLAKE2b Merkle 树求根，只对根做一次 Ed25519 签名；转发节点不重签，接收节点每批验一次根，部分转发用 Merkle 证明。
- **加密从每条消息一次 AEAD 降为每个 pack 一次**：多个 `OriginBatch` 合并成一个 `Pack`，整个 pack 做一次 XChaCha20-Poly1305；控制帧保持单帧加密且优先发送。
- **数据面读一次、批应用**：同一 `(dataset, origin, range)` 只查一次 journal、编码一次，再按各下游分别加密；接收侧一个 pack 在一个 SQLite 事务中应用，WAL 加批提交，捕获热路径仍与原事务一致。
- **快照从逐行 LWW 合并改为按 origin 原子安装**：`SnapshotManifest` 由 origin 签名，分页拉取、可续传；安装事务删除并替换该 origin 名下的全部单元格，再重建受影响行，补上“墓碑被 GC 后落后节点旧行无法删除”的正确性缺口。
- **租约从空实现改为可选的玩家 Fence**：用 `(term, counter)` 作为每玩家代次，由 leader 向多数节点持久化后授予；行级携带 fence，旧代次写入被拒绝，新持有者等待封存水位追平后才放行。该模式默认关闭，因为需要业务写入入口配合。

预期稳态指标（30 节点、同机房或内网）：每节点长连接 6～7、线程 4、每 128 条变更 1 次签名与每接收节点 1 次验签、每 128 条变更 1 个 pack 帧；不再出现发送队列满阻塞调用线程 10 秒的路径。

## 1. 现状与瓶颈

当前数据面已经具备 HLC、单元格 LWW、行墓碑、压缩 floor、快照水位证明、逐条 Ed25519 签名和逐帧 AEAD，正确性基础完整。问题集中在它们被放到了错误的粒度上：

| 位置 | 现状 | 30 节点时的代价 |
| --- | --- | --- |
| 建连 | `SyncLink::start()` 为每个其他节点启动一条 `dialLoop`；`SyncLink::dialLoop()` 对每个节点建立 TCP 连接并保持，`Connection` 各有 `readerThread`、`writerThread` | 每节点 29 条连接、58 条读写线程、29 条拨号线程，加 accept 与 tick 约 90 条线程；全集群 435 条 TCP 边 |
| 发送阻塞 | `Connection::queueFrame()` 在 `kMaxQueueBytes = 8 MiB` 满时 `wait_for(10s)`；`sendSecure()` 在持 `sendMutex` 下完成加密并调用它 | 任一慢节点可让调用线程（数据 tick 或控制 tick）停顿最长 10 秒；队头阻塞扩散到所有数据集 |
| 逐条认证 | 捕获时对每个 `ChangeSet` 调 `signChangeSet`；`SyncData::handleChangeBatch()` 对每条 `ChangeSet` 调 `verifyChangeSetSignature` | 1000 条/秒写入意味着 origin 每秒 1000 次 Ed25519 签名、每个接收节点每秒 1000 次验签；30 节点下每秒数万次验签与逐条编解码 |
| 逐条加密 | `Connection::sendSecure()` 对每条 `SyncMessage` 调一次 `SecureSession::seal` | 每个 pack 级小消息各一次 AEAD，tree 转发时每条边重复加密与内存拷贝 |
| 重复读库与编码 | `SyncData::pushDelta()` 对每个连接分别按 `(origin, from, to)` 调 `readJournal`、编码并发送 | 连接数线性增长时，同一批日志被读取、编码 N 次；根/中继节点成为 CPU 与磁盘热点 |
| 逐条提交 | 每条 `ChangeSet` 单独一次 `applyBatch` 事务 | SQLite 提交与 fsync 次数等于变更条数，批处理收益被抵消 |
| 全互联语义 | 树只限制常规推送目标，但 `SyncLink` 对全部成员保持连接；`broadcast()` 与快照请求可走任意直连 | 连接、线程、握手和重连成本是 O(N²)，树只省了部分数据出口 |
| 快照 | `handleSnapshotEnd()` 逐行 LWW 回放并写水位，不删除本地多余行；按表逐页拉取 | 墓碑随版本 GC 回收后，长期离线节点本地的已删除行不会被快照清除；快照期间持续占用在线连接与发送队列 |
| 玩家租约 | `handleLeaseGrant()` 为空实现，`mLeaseEpoch` 只写不读 | 切服后短暂陈旧，且无法阻止旧节点异步写覆盖新服数据 |

## 2. 目标、非目标与约束

**目标**

1. 30 节点、静态成员、全量复制不变的前提下，把每节点连接数、线程数、每千条变更的密码学运算次数、SQLite 提交次数、读库次数降为常数或有界值。
2. 安全强度不下降：节点间双向认证、前向保密、逐跳 AEAD、来源不可伪造、防重放、抗跨数据集/跨 origin 替换、解码内存有界全部保留。
3. 补上快照删除语义与玩家切服一致性这两个已知缺口；前者默认开启，后者可选开启。
4. 保持 AP 数据面：任意节点可写，不等待选主或网络提交；控制面仍只负责选主、路由维护、裁剪水位协调与可选 Fence。

**非目标**

- 不做分片、不做按数据集或区域的局部复制；每个节点仍保存全量数据。
- 不引入外部依赖（不替换为 TLS 1.3、不引入 Raft 日志库）；复用现有 libsodium、asio、SQLite。
- 不实现动态成员扩缩容；`Nodes` 仍为静态配置。
- 不提供跨服线性一致读；玩家 Fence 只解决同一玩家的“先封存旧写、再追平放行”，不改变全局异步复制语义。
- 不解决全量复制的存储上限与 SQLite 单写者上限；它们由 batching、WAL 和容量规划缓解，彻底解决需要分片。

**约束**

- 数据面不依赖 leader 提交；leader 故障时本地写入继续，恢复后按日志与快照收敛。
- 成员私钥被攻破视为该节点自身 origin 完全失陷，但不得借此伪造其他 origin 或跨数据集内容。
- 不增加每节点随连接数增长的线程；不在持锁路径发网络或等待网络。

## 3. 拓扑：静态脊图（Spine Graph）

### 3.1 构造

将所有成员按 `NodeId` 升序排列为 `ids[0..N-1]`，`ids[0]` 为拓扑根；`Spine.Fanout` 默认 5。按层序把后续节点依次填入前一层节点的空位，即对 `i > 0`：

```
parent(i) = ids[(i - 1) / fanout]
depth(i)  = floor(log_fanout(i * (fanout - 1) + 1))
```

30 个节点、`fanout = 5` 时树高为 2：`1 + 5 + 24 = 30`，每个节点最多 1 父、5 子。拓扑只由静态成员表和配置决定，**不随 leader 改变，不需要定期重建与广播**。节点重启、重复握手得到同一结果。

每个非根节点计算有序的 `备父候选表`：

1. 同父兄弟，按 `NodeId` 环形后继；
2. 同层相邻父组的节点，按层序环形后继；
3. 逐级向上的祖先节点（同组全部候选不可达时使用；根失效时由其子节点依靠同层兄弟保持连通）。

备父连接**不在稳态保持**，只在主父连接失效时按候选表依次握手尝试，成功即发送 `SpineAttach` 宣布临时父关系，并进入数据转发邻居集合。这样避免为备父维护长连接与额外线程，也避免多个子节点在同一时刻涌向同一节点：候选按 `NodeId` 错开，失败再顺延。

### 3.2 连接与度数

- 一条 TCP 连接双向复用（父/子关系只计一条边），最终由 `NodeId` 较小的一侧拨号，避免重复连接。
- 稳态：每节点 `1 父 + ≤5 子 = ≤6` 条连接，全集群 29 条树边。
- 主父失效切换期间：新增 1 条临时备父连接，每节点 ≤7；备父接收端临时多出 1 条连接，最坏 ≤8。
- 根失效时其 5 个子节点各自按候选表接到同层兄弟，同层形成连通环状结构；新一轮选主选出 leader 后，数据面无需整体重算树，泛洪继续覆盖存活子图。若某个分区与多数派断开，数据仍可在分区内收敛，重连后再合并。
- 新节点启动、旧节点重连均只连接自己的父与直接子，不再对未连接成员拨号。

### 3.3 路由与转发

树边提供两类通信：

| 方式 | 用途 | 规则 |
| --- | --- | --- |
| 逐跳单播 | 投票响应、`RequestRange`、快照分页请求、`SpineAttach`、Fence 协调 | 按静态树计算下一跳：目标在本节点子树则下行走对应子节点，否则上行父节点；父不可用时使用当前临时父。每跳 `TTL = Spine.MaxHops`，默认 12 |
| 受控泛洪 | 新 `OriginBatch`/`Pack`、`Heartbeat`、`VoteRequest`、`FenceCommit`、拓扑临时边通知 | 沿所有树边（含当前临时边）转发，入口邻居不回发；按 `(source, msgId)` 在 LRU 中查重，命中即丢；每条消息带 TTL 与来源节点身份 |

所有记录型消息用 `(sourceNode, messageSeq)` 作为 `msgId`。节点维护 `seen` 环表，容量 `Spine.FloodDedupEntries = 4096`、TTL 30 秒，只用于抑制泛洪回环，不承担应用层幂等；应用层仍由 `(dataset, origin, seq)` 的 `applied` 与 pending 去重。

数据面不需要严格树形先后：每个 `OriginBatch` 只沿每条树边传输一次，节点验签后向除入口外的所有邻居继续转发；若某节点尚未补齐缺口，转发不受影响，缺失部分由 `Vectors` 与 `RequestRange` 另行补齐。这消除了“必须按父子严格顺序”对切换的约束。

### 3.4 控制面在脊图上运行

- **心跳与水位聚合**：leader 周期性泛洪 `Heartbeat(term, epoch, hbSeq, trimAdvice)`。每个节点记录首次到达的入口邻居为 `upstream`，向其余邻居转发；经 `HeartbeatAckWindowMs`（默认 `min(100, heartbeatMs/4)`）收集下游 ACK 后，把自己的在线状态与各 origin 已应用水位按“逐 origin 最小值”合并，沿 `upstream` 回传。leader 因此得到以自己为根、由脊边构成的临时生成树上的聚合水位，不需要固定树根是 leader。
- **选主**：`VoteRequest` 以候选者为中心泛洪，投票响应沿逐跳单播返回；每条投票仍带投票节点对 `(term, candidate, epoch)` 的 Ed25519 签名，leader 资格仍按 `SyncConfig::quorum(N)` 判定。多跳不改变法定人数定义，分区两侧不可能同时获得多数。
- **心跳任期**：保留当前修正后的 `message.term == mTerm` 判定，合法更高 term 的心跳仍使旧 leader 下台。
- **裁剪水位**：leader 根据聚合 ACK 计算每个 origin 的 `safe`，在下一轮心跳携带 `trimAdvice`；各节点裁剪到本地安全值与 `trimAdvice` 的较小值。`Journal.OfflineGraceMinutes`、`MaxEntries` 的现有语义保持不变。
- **不再有 `TreeUpdate` 全量广播**。`TreeUpdate` 在 v2 中废弃，仅 v1 兼容路径保留。

## 4. 传输引擎

### 4.1 线程模型

每节点固定线程：

| 线程 | 数量 | 职责 |
| --- | --- | --- |
| I/O 线程 | `Transport.IoThreads`，默认 2 | 运行 `asio::io_context`：accept、connect、异步读、异步写、定时器、心跳与调度回调；每个连接绑定一个 `strand`，同一连接的读写状态不并发 |
| Worker | `Transport.WorkerThreads`，默认 2 | 批签名/验签、Merkle 计算、解码校验、SQLite 批应用、快照分页与摘要；按 dataset 串行队列保证同一数据集只有一个写事务 |

总计 4 条常驻线程，不随连接数、数据集数或快照会话增加。备选：当 `WorkerThreads` 配置为 0 时由 I/O 线程执行（仅适合调试与小集群）；快照导出和摘要计算可借用独立短生命周期任务，但仍在固定 worker 池内。`SyncService::start()` 不再创建 `mAcceptThread`、`mDialThreads`、`mTickThread`，所有定时器改用 `asio::steady_timer` 投递到 I/O 线程；`stop()` 关闭 acceptor 与全部 socket、取消定时器、排空 worker 池并 join I/O 线程，无 detached 线程。

### 4.2 连接生命周期

1. 连接对象由 `shared_ptr` 持有，I/O 回调捕获 `shared_ptr` 保证存活；`stop()` 后所有回调看到 `stopping` 标志直接返回。
2. 读取：`async_read` 先读 4 字节长度再读 body；单帧绝对截止时间 `FrameDeadlineMs`（默认 5000）从首字节到达开始，不随滴漏刷新；超过 `maxFrameBytes` 或超时立即关闭。
3. 握手：握手帧限制 64 KiB、绝对超时 `HandshakeTimeoutMs`（生效值仍保留现有上限约束）；验签任务投递 worker，期间暂停该 socket 读取；限制并发握手数与每 IP 频率、封禁逻辑保持现有实现。
4. 写入：每连接一个按优先级分档的异步队列，`async_write` 一次只挂一个缓冲区；写完成后再取下一档。队列由“控制 / 数据 / 快照”三档组成：
   - 控制档预留 256 KiB，优先发送，正常不会被数据阻塞；
   - 数据档与快照档共享剩余配额，默认总上限 `Transport.QueueBytes = 4 MiB`；
   - 超过配额时，数据不阻塞调用方：该连接在对应 dataset 上标记 `blocked`，由 `Vectors`/ACK 驱动重试；快照按请求-响应拉取，天然不会堆积；
   - 低优先级帧被丢弃不丢数据正确性，因为接收侧凭 `applied` 与 journal 可重新请求；连续超时或队列持续满超过 `WriteStallMs` 则关闭连接并依赖重连修复；
   - 控制档也满（对端长期不读）时关闭连接，避免控制心跳被无限延迟而引发错误选主判断。
5. 队列与 `sendMutex` 不再包裹“编码并等待 10 秒”的路径。`send()` 只做入队或立即返回失败，永不阻塞调度线程、worker 或捕获线程。

### 4.3 调度与锁规则

- 控制面状态（任期、投票、leader、心跳聚合）只在 I/O 线程或调度 strand 上修改；数据面状态（applied、pending、dirty）由 dataset 串行队列保护；SQLite 写入只在 worker 的 dataset 串行队列中发生。
- 固定锁顺序：`connection 队列锁 → dataset 状态锁 → SQLite 事务锁`。任何路径不得反向获取；不得在持锁时调用网络发送或等待 worker 结果。
- 应用结果（批确认、markDirty、发 ACK）在释放 dataset 锁后，以投递方式交回 I/O 线程发送。
- 数据结构选择：连接队列用互斥量保护的小临界区（入队/出队本身不做 I/O），其余状态尽量单线程归属，减少锁竞争。

## 5. 协议 v2：批认证与 pack 加密

### 5.1 能力协商与版本

- 新握手版本号 `4`，携带能力位图：`BatchV2 | PackV2 | Spine | Digest | Fence`；双方取交集。版本 4 握手只发生在 v2 监听端口。
- 为避免升级期间旧二进制收到未知握手版本而断开，v2 使用独立监听：`Transport.Port` 保留 v1/v3 握手与 v1 消息，`Transport.V2Port` 默认 `Port + 1`（24458）提供 v2 握手与 v2 帧。新节点在 `Protocol = "auto"` 下同时监听两个端口：优先连接对端 `V2Port`，握手失败（对端为旧程序）则回落到 v1 端口，并把该对端标记为 legacy。legacy 对端之间仍按现有全互联 v1 通信；新节点对 legacy 对端使用 v1 消息，对 v2 对端使用脊图与 pack。v2 对端之间全部连接就绪后，旧的全互联链路只保留给 legacy 对端。
- `Transport.Protocol` 取值：`v1`（保持现状）、`auto`（默认迁移值）、`v2`（仅接受 v2 对端，启动时若配置成员缺少 v2 能力则拒绝启动）。
- v2 消息类型（帧层 `P  = 40`）独立编码；下表沿用现有 16 位消息号空间，新增类型从 31 开始：

| 类型 | 编号 | 说明 |
| --- | --- | --- |
| `Pack` | 31 | 加密帧类型，明文为若干 `BatchEnvelope`；不是 `SyncMessage`，不经过现有 `encodeMessage` |
| `SpineAttach` | 32 | 临时父关系声明，带 term、原父 ID、临时父 ID、TTL |
| `SpineAck` | 33 | 临时父关系确认或拒绝 |
| `HeartbeatAck`（已有编号 13 复用，新增聚合字段采用独立编码） | 13 | 保留 v1 类型号，v2 使用新字段布局，仅 v2 会话发送 |
| `FencePrepare` / `FencePromise` / `FenceGrant` | 34 / 35 / 36 | 玩家 Fence 的三条消息，见第 8 节 |
| `DigestSummary` / `DigestMismatch` | 37 / 38 | 按 origin 摘要交换与失配通知 |
| `SnapshotManifest` / `SnapshotPageRequest` / `SnapshotPage` | 39 / 40 / 41 | 快照元数据、分页拉取请求、分页响应（`SnapshotPage` 单独成帧，不进入 `Pack`） |

`Pack` 使用消息号 31，其余新增类型从 32 起连续编号；最终编号以实现时 `SyncProtocol.h` 的枚举为准。v2 的 `SyncMessage` 编码保持显式字段、长度前缀、小端；服务控制类的 `Heartbeat`/`Vote`/`Fence`/`Digest`/`Manifest` 使用各自独立结构体编码，不再塞进通用 `SyncMessage` 的可选字段，避免 v1 兼容分支判断。解码器只需同时识别 v1 与 v2 两套结构。

### 5.2 `OriginBatch`

一个 `OriginBatch` 只属于一个 `(dataset, origin)`，包含该 origin 连续 `seq` 的一组 `ChangeSet`：

- 最多 `Transport.MaxBatchLeaves = 128` 条、总编码载荷不超过 `Transport.BatchBytes = 256 KiB`；批聚合窗口 `Transport.BatchWindowMs = 2`，满额立即发出，不等窗口。
- 叶 `i` 对应 `seq = firstSeq + i`，要求 `leafCount = lastSeq - firstSeq + 1` 且序列连续；不连续的变化拆成不同批。
- 单条变化超过 256 KiB 时独占一个批，但仍不得超过 `Transport.MaxFrameBytes`；超过上限在捕获或封批处产生明确错误日志并停止广播该条（本地事务不回滚，避免本地与网络异常耦合；由运维提高上限或拆分大值）。
- **规范编码**：用于签名的字节流固定为 `payload = encodeCanonical(ChangeSetWithoutSignature)`，包含 dataset、origin、seq、HLC、每行 `table/key/kind/cells/次行 origin/行 HLC/逐格版本/fence`，全部使用长度前缀与小端定长整数，不允许 map 迭代顺序参与编码。`ChangeSet` 的 v1 签名字段在 v2 批中必须为空；解码时若非空直接拒绝，防止同一叶混用两套认证。

**哈希与签名**

```
leaf[i]  = BLAKE2b-256("LOIC.sync.v2.leaf\0" || payload[i])
node     = BLAKE2b-256("LOIC.sync.v2.node\0" || left || right)
root     = MerkleRoot(leaf[0..leafCount-1])          // 奇数层把最后一个节点直接提升到上一层
header   = "LOIC.sync.v2.batch\0" || u32(2) || dataset || u64(origin)
           || u64(firstSeq) || u64(lastSeq) || u16(leafCount)
           || u64(totalPayloadBytes) || root
signature = Ed25519(identityKey(origin), header)
```

- 签名者必须是 `origin` 自身节点，验证使用 `origin` 的钉住公钥；`dataset`、`origin`、`firstSeq..lastSeq`、`leafCount`、载荷总字节全部在签名内，跨数据集、跨 origin、截断、拼接、重排都会改变 `root` 或 `header`。
- Merkle 叶与内部节点使用不同域标签；奇数提升规则由 `leafCount` 唯一确定。签名前不依赖任何未签名字段决定树形。
- `ChangeSet` 的作者从“每条一签”变为“每批一根一签”。安全性等价于对每条变更的签名：伪造任一叶需要找到 BLAKE2b 第二原像或伪造 Ed25519；攻击者不能把另一批中合法叶替换进来，因为根不匹配且根签名不可伪造。批大小有上限，证明长度有上限。

**签名与持久化的关系**

- 捕获事务只把未签名 `ChangeSet` 写入 journal，不等待签名，保持本地提交延迟不变。
- 封批在 worker 中进行：读 journal 中未封批的连续行，计算叶哈希与根，调用 Ed25519 签名，然后在一个短事务中把批元数据写入 `_sync_batches(batch_id, dataset, origin, first_seq, last_seq, leaf_count, root, signature, created_at)`，并更新 journal 行的 `batch_id`、`leaf_index`（`_sync_journal` 增加两列；JSON 数据集在 `js_state` 中保存等价映射）。
- 每条 journal 行保存其所属批的 `batch_id`；批元数据保存全部叶哈希列表（`BLOB`，`leaf_count * 32` 字节）用于重建任意部分证明。日志裁剪删除 journal 行时，在同一事务内清理不再被任何行引用的 `_sync_batches` 记录，避免批元数据无界增长。重启后未封批的行重新封批：Ed25519 是确定性的，相同叶集合得到相同签名；若分组不同，新旧批都合法，接收侧按 `applied` 幂等处理。
- 这一设计使中间节点和重传路径可以在没有 origin 私钥的情况下，为任意子区间生成 Merkle inclusion proof；否则一旦转发节点重新组批就不得不重签，会破坏来源认证。

### 5.3 `Pack`

`Pack` 是 v2 的一个加密帧，其明文（AEAD 载荷）为：

```
u32 packVersion = 2
u16 envelopeCount                 // ≤ Transport.MaxEnvelopesPerPack = 32
envelope[envelopeCount]:
    u8  kind                      // 1 = OriginBatch，其他值保留
    u8  flags                     // bit0 FULL, bit1 PARTIAL
    BatchHeader (dataset, origin, firstSeq, lastSeq, leafCount, totalBytes, root, signature)
    u16 presentCount
    repeat presentCount:
        u16 leafIndex
        u32 payloadLen
        payload[payloadLen]
        if flags & PARTIAL:
            u16 leafCount, u16 pathLen, path[pathLen] * 32 bytes
```

- `FULL`：`presentCount == leafCount` 且按 `leafIndex` 升序全部给出，不含证明；验证方重算根后只验一次 Ed25519。
- `PARTIAL`：只给出区间内的叶，每叶附 inclusion proof；验证方逐叶用 `leafHash(payload)` 沿 `path` 重算根，只需核对该批头的一次签名；`pathLen ≤ 10`（叶数上限 128）。
- 编码与解码约束：`packVersion` 必须为 2；`envelopeCount`、`presentCount`、`pathLen`、`payloadLen` 在分配任何内存前用 `remainingBytes()` 校验下界与总长度（延续现有 `SyncCodec` 的预算检查方式）；任何 count 超过协议上限立即拒绝，不 `reserve` 不可信数量。整包明文总长不超过 `Transport.PackBytes`（默认 1 MiB，且不超过 `MaxFrameBytes - AEAD overhead`）。
- 一个 pack 只做一次 `SecureSession::seal(MessageType::Pack, plaintext)`。会话的 nonce、发送/接收计数器、AAD 绑定帧类型与计数器、自动 rekey、重放窗口全部不变；pack 内的每个 envelope 仍分别验证来源签名与 Merkle 根，传输加密与内容认证相互独立。快照页走 `SnapshotPage` 单帧，每个页一次 `seal`，因为快照不是稳态热路径，不需要为此扩大 pack 结构和等待窗口。
- 控制、Fence、心跳、摘要摘要等低频消息不进入 pack 的强制等待窗口，按单帧直接 `seal` 并走控制队列。
- 顺序：pack 内 envelope 按 `(dataset 字典序, origin 升序, firstSeq)` 排序，保证编码确定性；接收方不依赖包内顺序做应用，只依赖每个 origin 的 `seq` 连续性。

**部分批与重传**：`RequestRange(dataset, origin, from, to)` 返回的区间若恰好是某个完整原批，直接发 `FULL`；若跨原批边界，按原批切分成若干 `FULL`/`PARTIAL` envelope。中间节点读 journal 时只需读 `ChangeSet` 载荷 + `_sync_batches` 元数据，构造证明不再需要 origin 参与，因此 origin 离线时其他持有日志的节点仍可补齐区间。

### 5.4 旧协议兼容

- v2 节点在 v1 会话中仍按现状对每条 `ChangeSet` 做单条签名/验证（`signChangeSet`/`verifyChangeSetSignature`）；这些会话只与 legacy 对端存在。
- 当集群中存在 legacy 节点时，origin 在本地封批前仍会为每条变更生成 v1 签名副本供 legacy 路径使用；全集群升级到 v2 后关闭该副本生成（由握手能力与配置共同判断，`Protocol = "v2"` 时强制不生成）。
- 迁移期允许 v1 节点继续全互联，v2 节点之间走脊图与 pack；数据面在所有节点使用同一 `applied`、`pending` 与 LWW 规则，两条路径可以互通。全部节点升级后切换 `Protocol = "v2"`，v1 监听可关闭，旧连接自然淘汰。

## 6. 数据面

### 6.1 捕获与封批

- 捕获路径保持“业务事务 + `_sync_journal` + `_sync_applied` + HLC 同事务提交”，新增行级 `fence` 字段（仅第 8 节开启 Fence 时非零）。
- 提交后只执行 `markDirty(dataset)` 与唤醒调度，不在捕获线程做签名、哈希或网络发送。封批由 worker 异步完成；新本地写入持续到达时，`BatchBuilder` 按窗口或积攒到 128 条/256 KiB 封批。
- 每批生成后写入发送计划：按树邻居维护的已确认水位决定每个邻居需要的区间，目标邻居是本节点子节点、父节点（若父不是来源）以及收到变更的入口邻居之外的节点。实际热路径转发收到的批，不查库；只有新邻居/缺口补发才从 journal 读取并生成 `FULL`/`PARTIAL`。

### 6.2 接收、验证与转发

1. I/O 线程解密 `Pack`，把 `envelope` 列表交给 worker；此时不修改应用状态。
2. worker 对每个 envelope 验证批头签名、Merkle 根（或部分证明）、规范编码和字段一致性：`dataset` 在该节点允许列表、`origin` 合法且公钥已钉住、`seq` 区间连续、行结构符合 schema、HLC 在允许窗口内（`MaxHlcSkewMs`）、逐格版本归属与数量合法。失败则整 envelope 丢弃并计入 `verifyFailures`，对来源限频告警。
3. 验证通过后，按 destination 泛洪规则投递到 I/O 线程转发给除入口外的邻居。转发时**原样保留**批头、签名、叶与证明，只重新做下一跳的 pack 封装与 AEAD；中间节点不重签、不改写 payload。若已验证批完整且邻居只缺部分，可只发所需叶子并附原本保存的证明；若无法构造（例如缺批元数据），退回发送完整批。
4. 落地应用：按 `(dataset, origin)` 顺序进入 pending；只有 `seq` 连续且 `pending` 有界时合并为批；一个批（可跨多个 envelope 但同一 dataset）在**一个 SQLite 事务**内应用。`applyBatch` 改成接收 `std::vector<ChangeSet>`：按表预载版本（现有 `readCellVersionsBatch` 思路），内存中逐格 LWW 判定，批量写 journal/applied/业务行与 `_sync_cells`，事务提交一次。
5. pending 去重与上限维持 `kMaxPendingPerOrigin = 512`；新增对同一 origin 已应用批的快速跳过去重（缓存最后应用的 `(seq, batchRoot)` 集合的短窗口），避免泛洪导致重复解密后的重复验证；`applied` 仍是最终幂等依据。

### 6.3 转发与补发

- 热路径泛洪每个 `OriginBatch` 每条树边最多一次，节点用 `seen` 抑制回环；同一批从两条路径到达时，第二个方向因 `(origin, seq)` 已在 applied 或 pending 而被忽略。
- 每个邻居周期交换 `Vectors`（保留现有 1 秒节流，可配置），只汇报每个 dataset/origin 的 `applied/floor`；有缺口时沿树逐跳发送 `RequestRange`，中间节点若持有完整区间可直接响应（全量复制下多数节点持有），否则转发给下一跳，直到 origin 或拥有区间的节点。响应按 `PARTIAL`/`FULL` 组织，`RequestRange` 每来源限速。
- 新节点或长期离线节点：`Vectors` 发现本端 `applied < floor` 时，向 origin 路由 `SnapshotManifest` 请求；详见第 7 节。origin 离线时保留缺口并告警；本期不实现由其他节点代签快照。
- 所有向邻居发送的数据先经过“已确认/已计划”水位过滤，避免向已经拥有该区间的邻居重复推整批；过滤失败时仍可发送，由接收方幂等忽略，正确性不依赖过滤准确性。

### 6.4 SQLite 批处理与持久性

- 每个 dataset 一个串行应用队列；批应用一次事务提交。启用 WAL（`journal_mode=WAL`）、`busy_timeout` 与复用 prepared statement；`_sync_journal`、`_sync_cells` 的写入按批绑定，减少语句解析与提交开销。
- 新增数据集级持久性配置 `Durability = "Full" | "Normal"`：默认 `Full`（`synchronous=FULL`）保持现有掉电不丢已确认写入；对可重建的缓存/统计类数据集可显式设为 `Normal`（`synchronous=NORMAL`），掉电可能丢失最后若干批但可从其他副本恢复，文档要求在配置中逐个显式声明，不设隐式默认。
- 批提交失败（如 SQLITE_BUSY、磁盘满）时整批回滚，保留在 pending，按退避重试；连续失败进入 `blockedDatasets` 并告警，不丢弃日志。
- 本地业务事务与同步元数据仍在同一 SQLite 事务中，批处理只改变远端应用路径，不改变本地写事务语义。

## 7. 快照与摘要修复

### 7.1 按 origin 的快照模型

每个数据集里，一行当前值由多个 origin 各自贡献的单元格按 LWW 合成；`_sync_cells` 中每个 `(table,key,col)` 只保留胜出的 `CellVersion`，其 `version.node` 即该单元格的归属 origin。按 origin 分区后，各 origin 的单元格集合互不重叠，并且每个 origin 的当前状态集合可被其自身签名。

`InstallSnapshot` 对 `origin = O` 的语义：

1. 删除本地所有 `version.node == O` 的单元格（含 `col = -1` 墓碑）；
2. 逐格比较快照单元格与本地剩余的非 O 单元格，只有按 LWW（玩家归属行再先比 fence）胜出的才写入，落败的跳过；
3. 收集被删除与写入涉及的所有 `(table,key)`，按剩余单元格与其他 origin 的版本重新物化这些行：有活单元格则重建，否则删除行；
4. 把本地 `applied[O]` 推进到 `manifest.watermarkSeq`；安装前若本地 `applied[O] > watermarkSeq` 则拒绝，避免用过期快照回退状态，相等或更小时安装后取较大值。

由于 O 的已删除行最终表现为“O 名下没有任何单元格”，安装时删除 O 名下全部旧单元格即可清除墓碑已 GC 的旧行；其他 origin 仍持有的更新单元格不受影响。这修复了“离线节点本地旧行在集群删除后永不消失”的问题，同时保留按单元格合并的正确性。`retentionHlc` 的 stale 保护逻辑不变，继续防止已 GC 墓碑的旧写入复活。

### 7.2 Manifest 与分页协议

`SnapshotManifest` 由 origin 签名，覆盖：

```
dataset, origin, generation = 每个 origin 持久化的快照代次计数器（每次物化加一）
watermarkSeq = 物化时该 origin 的 applied 水位
pageCount, totalBytes, rootHash,
signature = Ed25519(identityKey(origin), "LOIC.sync.v2.snapshot\0" || canonical(以上字段))
```

- 生成：origin 在自身 dataset 的读事务中取得一致视图，把 `version.node == origin` 的单元格按 `(table, key, col)` 排序，按 `SnapshotPageBytes`（默认 256 KiB）切页，计算每页哈希后构造页 Merkle 根；manifest 签名一次。页数据与 manifest 写入本地临时表 `_sync_snapshot_pages(gen, page_index, payload, hash)`，并原子替换旧 generation（保留上一代直到过期）。代次计数器与 `applied` 分离，因为 origin 名下的单元格集合还会被其他 origin 的更新覆盖，不能只用 `cutSeq` 标识一份快照内容。这个物化步骤避免在网络拉取期间长期持有读事务，也使同一 manifest 可续传；代价是快照期间 origin 额外占用约一份自身单元格的临时磁盘，完成后清理。
- 请求：接收方向 origin 逐跳发送 `SnapshotManifestRequest(dataset)`，收到并验证 manifest 后先检查 `applied[O] <= watermarkSeq`、`totalBytes <= SnapshotStageBytes`（默认 64 MiB）、`pageCount <= SnapshotMaxPages`；不满足则拒绝并记录原因（本地更新的情况应等本地已应用后的状态或走摘要修复）。接收方建本地暂存表 `_sync_install_stage(gen, page_index, payload, hash)`，按页请求（同时在途不超过 2 页），每收到一页校验长度、索引与页哈希。
- 全部页到齐后计算页根并与 manifest 核对，验证通过的页集合才是可安装状态。接收方在**一个 SQLite 事务**中执行 7.1 的替换与重物化，并更新 applied。幂等：相同 generation 重复安装无副作用；不同 generation 覆盖旧的未完成暂存。
- 失败与续传：连接断开或超时后保留已校验页，`SnapshotResumeWindowMs`（默认 10 分钟）内可用同一 manifest 继续请求剩余页；generation 不一致或过期则丢弃暂存重来。接收并发上限 `Repair.MaxInboundSnapshots = 2`，避免多 origin 同时安装占满 worker 与磁盘；发送方只需服务自己的数据，不维护推流队列。
- 来源限制：manifest 签名者必须等于 `origin` 且等于实际提供页的对端节点；页数据只在该连接上传输，不接收第三方转发的“他人快照”。这保持“单个节点不能伪造其他 origin 状态”的约束；代价是 origin 永久离线时，其名下历史单元格无法通过签名快照恢复，只能等 origin 回归或走运维重建（见第 15 节待决策）。

### 7.3 摘要修复（anti-entropy）

- 每个节点周期性（`Repair.DigestIntervalSeconds = 300`，默认仅在空闲/低频时启用）为每个 `(dataset, origin)` 计算摘要：把该 origin 名下所有单元格按 `(table, key, col)` 排序，叶子为 `BLAKE2b("LOIC.sync.v2.cell\0" || canonical(cell))`，计算 Merkle 根，并记录 `(count, root)`。摘要只覆盖本地已应用的 origin 单元格集合。
- 摘要沿树邻居交换 `DigestSummary(digestRound, dataset, origin, count, root)`，可批量放入一个控制消息（30 origin × 7 dataset ≈ 210 项，约 10 KiB，远低于 pack 上限）。邻居比较：
  - 摘要相同但 `applied` 不同：仅等待或拉取增量，无需快照；
  - 摘要不同且一方 `applied` 落后到 floor 以下：落后方发起快照；
  - 摘要不同且两者 `applied` 相同（或都高于 floor）：说明单元格集合分歧（丢包、异常安装或恶意转发未影响签名但导致本地应用遗漏）。节点向 origin 请求重发该区间的 `PARTIAL` 批，或直接重新请求快照；同时记录 `digestMismatches` 与限频告警。
- 摘要修复是补充检测层，不替代 `applied`、`Vectors` 与快照；默认低频避免 30 节点每 30 秒反复扫表。计算摘要按表分片在 worker 中增量进行，一轮未完成不重叠启动下一轮。
- 摘要用于发现“同水位但内容不同”，网络分区恢复、进程崩溃恢复都受益；它不能替代快照对删除行的处理。

## 8. 玩家 Fence（可选，默认关闭）

### 8.1 语义

对每个 `xuid` 维护单调代次 `fence = (term: u32 << 32) | counter: u32`。任意时刻集群最多只有一个节点持有某 `xuid` 的当前代次并可写入其玩家行；旧持有者的写入在接收端被拒绝，新持有者只有在封存水位追平后才放行玩家数据。

Fence 只作用于玩家归属行（规范键 `x:<xuid>` 或所在表含 `xuid` 列且 `row.xuid == xuid` 的行）；引用玩家的其他表（如交易记录、日志行）不参与 fence，继续走普通 LWW。

### 8.2 获取流程

1. 玩家在节点 B 登录触发 `SyncRuntime::claimPlayer(xuid, uuid)`；`PlayerFence.Mode = Off` 时保持现行为（仅本地认领并异步请求租约）。启用时进入 `acquire`：
2. B 把 `FencePrepare(xuid, holder=B)` 发送给当前 leader；若 B 自认为 leader 则本地发起。leader 必须确认自己仍是当前 term 的 leader（收到更高 term 即拒绝并重定向）。
3. leader 生成 `fence = (currentTerm << 32) | (++counter)`。同一 term 内 `counter` 单调递增；节点重新当选必然进入更高 term，高位已大于所有历史授予，因此 leader 无需跨任期持久化 counter，也无需先向多数查询历史值。term 接近 `2^32 - 1` 时拒绝授予并告警。
4. leader 向多数派发送 `FencePrepare`（含 leader 签名、term、xuid、fence、holder=B）。每个接收节点校验 term 与自己已知最高 term，持久化 `_sync_fences(xuid, fence, holder, term, updated_at)`（本地 `data/sync/fence.db`，跨数据集共享），若本地此前持有该 xuid 的旧代次则标记为已封存，并回 `FencePromise(term, xuid, fence, sealedSeqVector)`；`sealedSeqVector` 是该节点自身 origin 在各参与同步的 dataset 中的当前连续提交水位（用于后续追平）。
5. leader 收到多数（含自己）持久化确认后，向 B 返回 `FenceGrant(xuid, fence, quorumWatermark)`，并向脊图泛洪 `FenceCommit(xuid, fence, holder=B)` 供其他节点更新本地表。未获多数则返回失败，B 拒绝或延迟该玩家的数据写入。
6. B 持久化自己的 fence，并等待本地已应用的各 origin 水位覆盖 `quorumWatermark` 中对应 origin 的值。满足后才把玩家标记为 ready，允许业务写入；等待超时则玩家保持只读/拒绝数据操作，稍后重试，不允许带陈旧数据放行。

### 8.3 写入与拒绝

- 捕获层在写入 `_sync_journal` 前对每个玩家归属行查询本地 fence 表：只有本地节点是该 xuid 的当前 holder 时才允许写入，行级 `fence` 填当前代次；非 holder 写入或拿不到有效 fence 时让当前 SQLite 事务失败回滚（需要 `SyncCapture` 的事务前置校验钩子返回错误，业务提交方能收到失败并处理，而不是提交后再丢弃）。这要求同步层向存储提交路径提供一个可失败的校验点，是本方案对现有代码侵入最大的一处。
- 远端应用时，对带 `fence` 的玩家行检查 `row.fence >= localFence[xuid]`；小于则整行拒绝，`fence < 当前已知` 的整批中其他非玩家行仍正常按 LWW 处理（拒绝粒度为行），计入 `fenceRejected` 并限频告警。若本地尚无该 xuid 记录且行带 fence，则接受并学习该 fence（用于未参与 prepare 的节点）。
- 旧 holder 在分区期间提交的玩家行会留在它自己的本地数据库里，重连后这些带旧 fence 的批会被集群拒绝。此时向该旧节点触发该 xuid 的重新拉取/快照覆盖，纠正其本地物化状态；本地插件已经发生的副作用无法自动撤销，文档必须明确这一边界。
- 版本全序扩展为 `(fence, wall, logic, node)`，其中 `fence = 0` 表示非玩家行或未启用 Fence 的旧数据。玩家归属行的 fence 优先于 HLC 比较，因此新持有者的写入在语义上必然压过旧持有者即使后者的 HLC 更大；`_sync_cells` 增加 `fence` 列，旧数据默认 0，不需要重写已有行。
- `PlayerFence.Mode`：`Off`（默认，行为同当前）；`BestEffort`（只封存在线节点、不等待多数，不保证分区安全，仅减少切服竞态）；`Quorum`（上述完整流程，要求多数可用，网络无多数时玩家数据写被拒）。前两者分别适合灰度与兼容旧插件，生产推荐经审核后使用 `Quorum`。
- 开销与限流：每个登录一次 1 次到 leader 的往返 + leader 到多数的一轮 `FencePrepare`/`Promise`。大批玩家同时登录时，leader 把 10ms 窗口内的多个 `FencePrepare` 合并为一个批量消息发往多数；每个节点对 `xuid` 的 prepare 做速率限制，避免恶意节点刷控制面。30 节点、常规切服频率下负担可接受；若未来切服频率很高，需要把 Fence 纳入复制日志或做玩家级缓存，不在本期范围。

## 9. 安全分析

| 威胁 | 现有基础 | Spine 后的防护 |
| --- | --- | --- |
| 非成员连接/中间人 | v3 握手：Ed25519 双向认证 + X25519 ECDHE + HKDF(PSK) + XChaCha20-Poly1305，TOFU/pinning | v4 握手保留全部步骤，增加能力位与版本绑定；握手完成前的明文帧仍受现有 64 KiB、绝对超时、并发与 IP 限频限制 |
| 伪造/篡改变更 | 每条 `ChangeSet` 由 origin 签名，接收方按 origin 钉住公钥验签 | 每批 Merkle 根由 origin 签名；叶哈希域分离；批头覆盖 dataset、origin、seq 区间、叶数、总长度；转发节点不重签也不可信，任何改写都会导致根不匹配；部分证明受 10 层上限约束 |
| 跨上下文重放 | 签名包含数据集、origin、seq 与 HLC | 批签名额外绑定协议版本、首尾 seq、叶数与整批长度；传输层仍有会话计数器、重放检测与自动 rekey；应用层按 applied 幂等；同一批经多条树边到达不会重复应用 |
| 恶意节点伪造其他 origin | 按 origin 查公钥 | 不变；Merkle 证明只能证明“某叶属于某 origin 签过的批”，不能把叶归到别的 origin；快照 manifest 只能由 origin 签，页只能从 origin 的连接获取 |
| 恶意节点选择性转发/丢包 | 无显式检测 | 脊图多路径泛洪 + `Vectors` 缺口补发 + 摘要修复可发现同水位内容分歧并告警；不能防止合法节点持续拒绝服务，但该节点只能拖慢不能污染数据 |
| 资源耗尽（伪造计数、超大帧、证明爆炸） | 现有 frame/解码预算、快照会话与 pending 上限 | 所有 v2 计数先按 `remainingBytes()` 校验再分配；`leafCount ≤128`、`pathLen ≤10`、`envelopeCount ≤32`、`pageCount` 与 `totalBytes` 上限、pack 总长上限；待处理批、pending、暂存页、快照会话均有界 |
| 重放旧 fence/旧批次 | 无 fence | fence 单调且持久化到多数；旧代次行被拒；快照要求本地 `applied <= watermarkSeq`，过期 manifest 不会回退状态 |
| 时钟投毒 | `MaxHlcSkewMs` 超窗拒收、握手时间戳偏差限制 | 语义保留；批签名覆盖 HLC，接收端逐行检查；批处理不绕过窗口检查 |
| 静默磁盘损坏/分歧 | 无 | 摘要修复发现同水位内容差异；快照安装有页哈希、根哈希与 manifest 签名；发现后告警并可重新拉取，不自动相信单方节点 |

**安全边界不变**：持有合法私钥的节点仍可任意写它自己 origin 的数据，并可拒绝服务、丢弃转发；Fence 只能约束“谁有资格写玩家行”，不能阻止一个已被攻破的节点在它持有 fence 期间写错误值。若需要更强约束，需要引入基于业务语义的审计或签名策略，不在本期承诺内。

## 10. 30 节点性能与容量预算

| 项目 | 现状（30 节点） | Spine 方案 |
| --- | --- | --- |
| 每节点 TCP 连接 | 29（全互联 435 边） | 稳态 ≤6（1 父 + ≤5 子），故障切换瞬时 ≤8 |
| 每节点线程 | 约 90（29 连接 × 2 + 29 拨号 + accept + tick） | 固定 4（2 I/O + 2 worker），不随连接或数据集增长 |
| 每 128 条变更的 origin 签名 | 128 次 Ed25519 | 1 次 Ed25519（根） |
| 每接收节点的验签 | 128 次 | 1 次/批；完整批重算根，部分批每叶 O(log 128) BLAKE2b 哈希 |
| 每 128 条变更的 AEAD 调用 | 128 次/连接 | 1 个 pack/连接（每跳一次封装） |
| 读取 journal | 每个下游连接各读一次 | 每 `(dataset, origin, range)` 读取、编码一次；热路径直接转发，不读库 |
| SQLite 提交 | 每条一次 | 每批每 dataset 一次（最多 128 条合并） |
| 发送队列满 | `wait_for(10s)` 阻塞调用线程 | 非阻塞入队；满则标 blocked/断开重连，控制档有保留额度 |
| 快照 | 推流占用连接队列，逐行 LWW 合并且不删除旧行 | 拉取式分页、manifest 签名、按 origin 原子替换、可续传 |
| 数据面完整覆盖的边数 | 435 条直连上的过滤推送 | 29 条脊边各传一次（受控泛洪，去重） |

**CPU 估算（需要 Phase 0 实测确认，不作为承诺）**

- 假设每批 128 条、单条编码 500 字节，则每批约 64 KiB。
- 1000 条/秒写入 ≈ 8 批/秒。origin 每秒 8 次 Ed25519 签名；每个接收节点每秒 8 次验签，30 节点全网约 232 次验签/秒。Ed25519 验签约 1～3 万次/秒/核量级，占比不到 1 个核的 2%；批内 Merkle 叶哈希与 AEAD 也是每秒数 MB 级，远低于现代 CPU 的加密与哈希吞吐。
- 根节点最大转发扇出 5，出入口带宽约为单份变更流的 5 倍，而不是 29 倍；每跳只多做一次解密与一次加密。控制流量随心跳与 Fence 线性增长，但心跳为极小的聚合帧；Fence 仅发生在玩家登录/切服时，并做批量合并。
- SQLite 是新的首要瓶颈：批提交把提交次数降为 1/128，WAL 与批量绑定降低语句开销；`Durability=Full` 下仍受 fsync 延迟限制。若基准显示批提交仍是天花板，下一阶段再考虑对 `_sync_journal` 与业务表使用独立提交组或数据集分库，不在本方案内偷换成弱持久性。

**延迟目标**：同机房内网、30 节点、批窗口 2ms、树高 2 的条件下，小变更端到端传播（本地提交到最远节点应用）目标 p50 < 10ms、p99 < 50ms；快照追平时间与同规模全量单表数据线性相关，要求安装事务按页批量绑定语句且可续传。实际目标值在 Phase 0 建立基线后固化到验收表。

**内存上界**：每连接发送队列 ≤4 MiB（含控制保留 256 KiB），每节点 8 条连接时发送缓冲上限约 32 MiB；接收侧单帧 ≤8 MiB、单 pack 明文 ≤1 MiB；pending 每 origin 512 条上限保持；快照暂存每节点 `2 × 64 MiB` 上限并可通过配置下调；worker 解码缓冲按 pack 大小临时分配，处理完即释放。所有上限在配置校验中检查，避免相乘后超出节点内存预算。

## 11. 配置与可观测性

新增或调整的配置（均在现有 `DatabaseSync` 下，未列出的保持原义）：

| 字段 | 默认 | 说明 |
| --- | --- | --- |
| `Transport.Protocol` | `"auto"` | `"v1"` 保持旧实现；`"auto"` 按对端能力使用 v1 或 v2；`"v2"` 只允许 v2 对端 |
| `Transport.V2Port` | `Port + 1` | v2 握手与消息监听端口；仅 `auto`/`v2` 时监听 |
| `Transport.BatchWindowMs` | `2` | 封批最长等待；满额立即发送 |
| `Transport.MaxBatchLeaves` | `128` | 单 `OriginBatch` 最大条数（硬上限 128） |
| `Transport.PackBytes` | `1048576` | 单 pack 明文最大字节数（且不超过 `MaxFrameBytes - 256`） |
| `Transport.IoThreads` | `2` | I/O 线程数 |
| `Transport.WorkerThreads` | `2` | 验签/应用/快照 worker 数 |
| `Transport.QueueBytes` | `4194304` | 单连接发送队列总上限；控制档保留 256 KiB |
| `Transport.FrameDeadlineMs` | `5000` | 单帧绝对读取截止时间（含首字节到读完整帧） |
| `Transport.WriteStallMs` | `5000` | 写停滞超过即断开重连 |
| `Transport.Durability` | `"Full"` | 默认 `synchronous=FULL` |
| `Transport.DurabilityOverrides` | `{}` | 按数据集名覆盖持久性，例如 `{"data:statistics":"Normal"}`；仅接受显式声明的可重建数据集 |
| `Spine.Fanout` | `5` | 静态树扇出；30 节点时树高 2，稳态每节点 ≤6 条连接 |
| `Spine.MaxHops` | `12` | 逐跳/泛洪 TTL 上限 |
| `Spine.FloodDedupEntries` | `4096` | 泛洪去重 LRU 容量 |
| `Repair.DigestIntervalSeconds` | `300` | 摘要交换周期，`0` 关闭 |
| `Repair.SnapshotPageBytes` | `262144` | 快照页目标大小 |
| `Repair.SnapshotStageBytes` | `67108864` | 单个快照暂存上限 |
| `Repair.SnapshotResumeWindowMs` | `600000` | 快照暂存保留时间 |
| `Repair.MaxInboundSnapshots` | `2` | 并发接收快照上限 |
| `Repair.SnapshotMode` | `"install"` | `"install"` 为按 origin 原子安装；`"legacy"` 回退现有逐行 LWW 快照，用于排障与回滚 |
| `PlayerFence.Mode` | `"Off"` | `Off` / `BestEffort` / `Quorum` |
| `PlayerFence.TimeoutMs` | `1500` | 获取 fence 与等待封存水位追平的总超时 |
| `PlayerFence.BatchWindowMs` | `10` | leader 合并多个玩家 Fence 请求的窗口 |

`SyncMetrics` 新增计数：`batchSigned`、`batchVerified`、`batchVerifyFailures`、`packFramesSent` / `packFramesReceived`、`packBytes`、`queueDropped`、`queueBlockedDatasets`、`floodDuplicates`、`snapshotInstallRows`、`snapshotInstallFailures`、`digestMismatches`、`fenceAcquired`、`fenceRejected`、`fenceTimeouts`、`applyTransactions`、`applyBatchRows`。`diagnostics()` 按数据集/对端输出：连接数、队列字节、当前父与临时父、树/邻居表摘要、每 origin applied 与 floor、最老 pending 年龄、最近快照状态、fence 持有者数量。`explainRow()` 保持兼容，并增加展示单元格版本与所属 origin 的能力。

## 12. 代码落点与存储变更

| 现有文件 | 变更 |
| --- | --- |
| `SyncConfig.h/.cpp` | 新增 `SyncTransportConfig`/`SyncSpineConfig`/`SyncRepairConfig`/`SyncPlayerFenceConfig` 字段与校验（扇出、线程数为正、批与页上限、端口不冲突、`Protocol=v2` 时对端配置要求等） |
| `SyncProtocol.h/.cpp` | 握手 v4 与能力位；`Pack`/`OriginBatch`/Merkle/证明/Manifest/Fence/Digest 编解码；严格剩余字节预算检查；保留 v1 编解码 |
| `SyncCrypto.h/.cpp` | 复用现有 Ed25519/BLAKE2b/AEAD；新增规范化签名辅助与批根签名封装 |
| 新建 `SyncBatch.h/.cpp`（或并入 `SyncProtocol`） | `BatchBuilder`、Merkle 根/证明、canonical ChangeSet 编码、批签名与验证 |
| `internal/SyncTopology.h/.cpp`（新） | 静态树计算、路由下一跳、备父候选、`SpineAttach` 临时边、泛洪去重与 TTL |
| `internal/SyncLink.h/.cpp` | 重写为 asio 事件驱动：双端口 accept、按树拨号、非阻塞队列、绝对超时、连接生命周期；删除 per-connection 线程与 `queueFrame` 的 10 秒等待 |
| `internal/SyncFrame.h/.cpp` | `Connection` 改为 strand/队列/邻居集合/快照拉取状态；发送队列按三档组织 |
| `internal/SyncControl.h/.cpp` | leader 选举沿泛洪运行；心跳聚合与 trimAdvice；删除周期性 `TreeUpdate` 重建；Fence 的 prepare/promise/grant 协调 |
| `internal/SyncData.h/.cpp` | pack 接收与转发；一次读库多次分发；`applyBatch(vector<ChangeSet>)`；按 origin 的 InstallSnapshot 与暂存/重物化；摘要交换；处理路径无阻塞发送 |
| `SyncJournal.h/.cpp`、`SqliteSyncSource.cpp`、`JsonSyncSource.cpp` | `_sync_batches` 表与 journal 批元数据；批量应用接口；`installSnapshot`、页暂存与按 origin 替换；`snapshotDigest`；WAL/持久性配置；`_sync_fences` 本地表（fence.db） |
| `SyncRuntime.h/.cpp` | `claimPlayer` 接入 `acquireFence`；`awaitPlayerReady` 查询；新增指标字段；生命周期改为启动/停止 I/O 与 worker |
| `SyncService.cpp` | 组合根接入新模块；移除 tick 线程，改用定时器；停止顺序与资源回收 |
| `SyncCapture` / SQLite/JSON 源捕获路径 | 玩家行 fence 校验钩子与行级 fence 填充；v1 兼容签名副本按模式生成；批封口后的 journal 批元数据回写 |
| `DatabaseSyncDriver.cpp`、`docs/dev/sync.md`、`docs/en/dev/sync.md` | 配置项、迁移说明、诊断字段、部署与回滚说明同步更新 |
| 测试 | 新增 v2 编解码/证明/批验证单测、脊图与泛洪模拟测试、30 节点内存/压力基准、快照安装删除语义测试、Fence 收敛测试 |

存储新增均为附加表，不修改已有表结构语义，便于回滚：`_sync_batches`、`_sync_snapshot_pages`、`_sync_install_stage`、`js_batches`/JSON 元数据键；`_sync_journal` 追加 `batch_id`、`leaf_index` 两列（旧代码忽略新增列，缺省为空时仍可按 v1 发送）。

## 13. 分阶段实施、验收与回滚

| 阶段 | 内容 | 独立可验收点 | 回滚 |
| --- | --- | --- | --- |
| 0. 基线与测试夹具 | 30 节点本地模拟（Docker/netns 或进程内 mock socket）、合成写入负载、现有 v1 基线数据：线程数、连接数、p50/p99 延迟、CPU/条、SQLite 提交数、内存峰值 | 产出基线报告；后续每阶段以此对比 | 不改生产代码 |
| 1. 事件驱动与脊图 | 新 `SyncLink` 事件循环、静态树、v2 握手/`SpineAttach`、控制面在脊图上运行、非阻塞队列；数据载荷暂用逐条签名 `ChangeSet`（不启用批认证），先验证连接/线程/控制面 | 线程 ≤4、稳态连接 ≤6、切换时 ≤8；慢节点不再阻塞 tick；选举/心跳/裁剪在 30 节点下稳定；故障注入通过 | `Transport.Protocol=v1` 切回旧栈；新栈保留在配置开关后 |
| 2. 批认证与 pack | 握手 v4、`OriginBatch`/Merkle/`Pack`、`_sync_batches`、批应用、一次读库多次分发；v1 兼容路径保留 | 每 1000 条变更 Ed25519 次数下降 ≥100 倍；pack 帧数与 AEAD 调用同步下降；30 节点 p99 与吞吐达到基线报告确认的验收值；鉴权负例全部拒绝 | `Protocol=v1`；新表不影响旧代码，旧节点继续按 v1 工作 |
| 3. 快照安装与摘要修复 | manifest/分页拉取/暂存续传/按 origin 原子安装/重物化；摘要交换与失配告警 | 墓碑 GC 后落后节点旧行被删除；快照中断可续传；篡改页/过期 manifest 被拒；摘要能发现同水位分歧 | `Repair.SnapshotMode="legacy"` 回到旧快照路径；`Repair.DigestIntervalSeconds=0` 关闭摘要；新表无副作用 |
| 4. 玩家 Fence | fence 表、prepare/promise/grant、捕获校验钩子、行级 fence、追平等待 | 并发切服无旧写覆盖；无多数时 `Quorum` 模式拒绝玩家数据写；旧节点分区写重连后被拒并纠正 | `PlayerFence.Mode=Off` 立即回到原语义；保留行级 `fence` 字段为零兼容旧数据 |

每个阶段都必须单独通过现有 `SyncStorageTest`/`SyncSecurityTest`/`JsonSyncTest` 及新增测试；阶段 1、2 不能同时改变存储语义，便于定位性能回归。阶段 3、4 的配置默认关闭或保持旧路径，直到审核与压测通过。

## 14. 验收与测试矩阵

**正确性**

- 全量复制收敛：30 节点随机写入/删除/清表/TimeFold/JSON 数据集，所有节点最终逐表逐单元格一致；
- 乱序与重复：批拆成 `PARTIAL`、重复投递、跨路径到达、断点重传，`applied`/pending 行为不变；
- 快照删除语义：某行先写入后删除，墓碑与版本被 GC，落后节点安装快照后该行消失；其他 origin 仍存活的单元格不被误删；
- 快照安装幂等与拒绝：相同 generation 重装无副作用，`applied > watermarkSeq` 或页哈希不符时整次安装回滚；
- Fence：并发双服登录、旧 holder 分区写入、leader 切换期间携带旧 term 的 prepare、多数不可用时 `Quorum` 拒绝；全部节点最终取新值并拒绝旧 epoch；
- 兼容：v1 节点与新节点混跑，legacy 路径的逐条签名仍被验证，全部升级后切 `v2` 无数据丢失。

**安全**

- 篡改批内任一字节/替换叶/交换两叶/截断批/伪造叶数导致根或证明失败；
- 用 A 的签名根提交到 B 的 origin、跨 dataset 重放、把旧批声称成更大 seq、非成员身份握手、重放旧握手与旧 pack 帧全部拒绝；
- 恶意大计数、长度溢出、超长证明路径、`pageCount` 与 `totalBytes` 欺诈在分配前被拒且内存不增长；
- 快照页替换、跨 origin 的快照请求、非 origin 节点提供快照全部拒绝；恶意节点无法通过快照压低其他 origin 水位；
- Fence 的 prepare 重放、降级 term、伪造 promise、未达多数却返回 grant 的路径全部失败。

**性能与稳定性**

- 在 30 节点、每节点持续本地写入并承担树转发的负载下，记录并对比线程数、连接数、CPU/千条、p50/p99 传播延迟、SQLite 提交数、发送队列峰值、快照安装时间；
- 慢节点测试：人为停止读取某一连接，其余连接的数据与心跳延迟不受影响，慢节点恢复后通过补发追平，不出现 10 秒调用线程阻塞；
- 故障注入：杀 leader、杀父节点、杀根节点、网络分区为 15/15 与 16/14（后者有一侧无多数）、磁盘满、SQLite BUSY、进程重启后 journal/批元数据/快照暂存恢复；
- 内存上界：周期采样进程 RSS 与各队列/表计数，验证稳态与恶意输入下不超过预算，pending、泛洪去重表、快照暂存与队列不泄漏。

完整构建与 Windows 目标验证仍按仓库 CI 执行；上述独立编解码与模拟测试应在本地 Linux 可运行，避免每次都依赖 Windows CI 发现结构错误。

## 15. 风险与待审核决策

**已识别的风险与缓解**

1. **拓扑根热点**：根固定为最小 `NodeId`，出度 5，承担比叶节点更高的转发带宽。默认 30 节点 2 层、最大扇出 5，流量只放大约 5 倍而非 29 倍；若将来规模扩大或根节点容量明显较小，可增加按容量加权建树，但需保证全节点计算一致，本期不做。
2. **控制面仍经 leader 协调**：心跳聚合与 Fence 都依赖 leader；leader 故障期间只影响控制面与 Fence，数据面继续本地写入与泛洪，选主完成后恢复。`Quorum` 模式下无多数时玩家数据写被拒，是有意的安全取舍。
3. **批处理增加延迟与内存**：2ms 窗口加树高 2 跳，内网影响有限；大值独占批受 `MaxFrameBytes` 限制；如果业务需要更低延迟可把窗口设为 0，代价是批变小。
4. **SQLite 单写者仍是最终上限**：批提交与 WAL 只能降低常数开销；未来若写入频率超过单库承受能力，需要数据集分片或分库，超出本方案范围。
5. **origin 永久离线**：签名快照只能由 origin 提供；origin 永久退出时其他节点不能重新签名其名下单元格。当前方案保留这一限制并显式告警，运维上要求先恢复 origin 或执行线下重建/成员重置。
6. **v2 实现复杂度**：批证明、双协议与快照安装增加代码面。通过分阶段开关、v1 保留、附加表与独立测试矩阵控制；在阶段 2 稳定前不默认启用 `Protocol=v2`。
7. **Fence 侵入写入路径**：需要业务提交方接受“玩家数据写在旧节点被拒绝并回滚”的语义；若不希望改变插件行为，可保持 `Off`/`BestEffort`，但后者不提供分区安全。

**需要审核确认的决策**

1. 拓扑默认扇出取 5（30 节点树高 2、稳态每节点 ≤6 连接）是否可以，还是希望扇出 6（稳态 ≤7，切换最坏 9 条连接）。
2. v2 迁移是否接受双端口（`Port` + `V2Port`）与 `auto` 过渡期；或者接受停机窗口内全部节点同时升级，从而省去双栈与 v1 兼容分支。
3. `Durability` 是否默认 `Full`（推荐，保持掉电语义），仅对明确可重建的数据集允许逐数据集设 `Normal`。
4. `PlayerFence` 默认值：`Off`（兼容优先）还是 `Quorum`（正确性优先，会改变无多数时玩家数据写入的可用性）；若启用，是否接受捕获路径提供可失败校验钩子。
5. 快照是否只允许 origin 本人提供（本方案现定），还是需要额外设计“跨节点缓存快照并由 origin 预签名”的机制，以支持 origin 永久离线时的新节点追赶。
6. 摘要修复默认周期 300 秒是否可以接受；更短周期会提高 30 节点下对 SQLite 的扫描频率。

方案本身不修改 `src/` 代码，仅提交本文供审核；确认上述决策后再按第 13 节阶段顺序实施。
