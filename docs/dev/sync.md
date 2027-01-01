# 数据库多服同步

> [!NOTE]
> 本文描述 LOICollectionA 1.19.0 引入的数据库多服同步（`DatabaseSync`）。当前版本支持基于 `BlockStore` 的 SQLite 数据集，以及基于 `JsonStorage` 的四个 JSON 数据集（`json:cdk`、`json:notice`、`json:script`、`json:playerdata`）。

`DatabaseSync` 把多台服务器的数据库组织成一个**无中心写入、最终一致**的集群：每个节点都能本地直接读写，控制面通过类 Raft 选举产生主服，数据面沿动态构建的树逐层分发逻辑变更。它融合了三类成熟技术的精简部分：

- **控制面**：任期、随机选举超时、多数派投票、心跳与主服重定向（Raft 的精华）；
- **数据面**：主服为树根、节点按父子关系逐级转发（分层树形广播）；
- **存储层**：混合逻辑时钟 + 单元格级 LWW + 删除墓碑（CRDT 的最小集）。

## 1. 设计目标与边界

| 目标 | 实现方式 |
| --- | --- |
| 任意节点可写 | 本地事务直接提交，不等待选主或网络确认 |
| 网络分区后收敛 | 每节点独立记录变更日志，重连后按向量缺口补发或走快照 |
| 不复制物理 SQL | 只同步“表名 + 规范行键 + 列值”的逻辑行，本地重新物化为块模型与 side 表 |
| 跨服玩家身份一致 | 以正版 `xuid` 为规范身份，`uuid` 仅作本地映射 |
| 安全传输 | 预共享密钥（PSK）握手、ChaCha20 加密、HMAC-SHA256 认证、防重放 |
| 低侵入 | 业务模块继续使用 `TypedTable` / `TimeFold`，同步由存储层自动捕获 |

边界说明：

- `behaviorevent` 数据集不参与同步（事件日志数据量大且强本地性），配置中会被忽略并记录警告；
- JSON 数据集需使用 `json:` 前缀并显式加入 `Datasets`（不在默认列表中），不支持的 `json:*` 名称会被跳过并记录警告；
- 成员列表是**静态配置**：每个节点都在 `Nodes` 中列出全部成员（包含自己），不支持运行期动态扩缩容；
- 同步是异步、最终一致的：本地写入立即生效，其他节点在收到变更后收敛，不提供跨服线性一致读。

## 2. 架构总览

```txt
            控制面（Raft-lite）                         数据面（树形分发）
   +----------------------------------+        +------------------------------+
   |  任期 / 随机超时 / 多数派投票      |        |  主服（树根）                  |
   |  心跳 / 租约 / Redirect(leader)   |        |    ├─ 子服 A                  |
   +----------------------------------+        |    │    └─ 孙服 A1             |
                   ↓                           |    └─ 子服 B                  |
        选出唯一主服并广播 TreeUpdate            +------------------------------+
                                              任意节点写入 → 沿父链上行 / 沿子树下行
```

### 2.1 控制面：Raft-lite 选主

- 每个节点维护单调递增的 `term`；选举超时在 `ElectionTimeoutMinMs ~ ElectionTimeoutMaxMs` 之间随机取值，先到期者发起投票。
- 候选者向全部成员请求投票，获得**多数派**（`floor(N / 2) + 1`）即成为主服；主服周期性发送 `Heartbeat` 维持权威，并延长本地租约。
- 收到更高任期的消息、或长时间收不到主服心跳时，节点主动降级并重新参与选举；主服掉线后其余节点自动选出新主。
- 非主服收到需要主服处理的控制请求时，返回 `Redirect(leaderId)` 指向当前主服；连接建立后双方交换 `Ready`、表结构与已应用向量。
- 建议把 `Nodes` 配置为奇数个投票节点，避免偶数节点在分区时无法形成多数派；运行时遇到偶数节点会打印警告。

### 2.2 数据面：树形分层分发

主服成为树根后，按当前**活跃连接**构建分发树并广播 `TreeUpdate{term, treeEpoch, parent, children, backupParent}`：

- 按节点 ID 顺序把成员填入可用父节点的空位，直到达到 `Tree.MaxDepth` 与 `Tree.MaxChildren`；
- 每个节点只与父节点、子节点及备父保持数据连接，不需要全互联；
- 本地提交的变更先写入本节点日志，再推送给树上的相邻节点；节点应用后继续向其子节点转发，从而把根部的出口带宽分摊到整棵树；
- 周期性与邻居交换已应用向量 `Vectors`，通过缺口请求 `RequestRange` 补齐丢失的区间；
- 父节点失联时，子节点在同一 `treeEpoch` 内改挂 `backupParent`；换主后新主递增 `treeEpoch` 并重建整棵树。

### 2.3 冲突与收敛

- 每个数据集独立维护变更日志，`(origin, seq)` 全局唯一标识一条 `ChangeSet`；`seq` 按来源严格递增。
- 应用端只接受 `seq == applied + 1` 的变更，重复或过期的 `seq` 直接幂等忽略；超前到达的变更暂存，并向对端请求缺失区间。
- 整个 `ChangeSet` 在一个本地 SQLite 事务中原子应用，不会出现“应用了一半”的中间态。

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

### 3.4 快照与日志裁剪

- 节点落后太多、所需区间已被裁剪时，会向对端发送 `SnapshotRequest`，对端以 `SnapshotBegin → SnapshotChunk → SnapshotEnd` 分块发送各表的当前行集；快照行同样按单元格 LWW 合并，应用幂等。
- 主服周期性计算日志裁剪水位：对每个 `origin` 取本地与所有已知节点已应用序号的最小值，裁剪该水位以下的日志，并受 `Journal.RetentionHours` / `Journal.MaxEntries` 约束。
- 裁剪只发生在主服且要求所有节点均已上报已应用向量；未知节点不会导致日志被误删。

### 3.5 聚合表（TimeFold）

TimeFold 表以 `@timefold:<名称>` 登记到同步层，行键为分桶键。开启同步后：

- 原生的增量 SQL（`col = col + delta`）在捕获路径中改为“读当前值 → 写绝对值”，保证每个变更携带完整绝对值而不是相对增量；
- 远端应用直接以 LWW 写入该绝对值，多服并发累加不会因重复应用而放大；
- TimeFold 在 `open` 时自动登记 schema，无需业务模块额外处理。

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
    "Port": 24457,
    "Secret": "",
    "Nodes": [
        { "NodeId": 1, "Address": "127.0.0.1", "Port": 24457 }
    ],
    "Datasets": [
        "data:settings", "data:blacklist", "data:mute", "data:chat", "data:market", "data:statistics", "data:tpa"
    ],
    "PlayerShards": 64,
    "Tree": { "MaxDepth": 3, "MaxChildren": 8 },
    "Election": {
        "HeartbeatMs": 500,
        "ElectionTimeoutMinMs": 1200,
        "ElectionTimeoutMaxMs": 2400,
        "LeaseTtlMs": 3000
    },
    "Journal": { "RetentionHours": 72, "MaxEntries": 200000 },
    "Transport": { "FlushIntervalMs": 50, "BatchBytes": 262144, "MaxFrameBytes": 8388608 }
}
```

| 字段 | 默认值 | 说明 |
| --- | --- | --- |
| `Enabled` | `false` | 是否启用数据库同步 |
| `NodeId` | `1` | 本节点唯一 ID，必须出现在 `Nodes` 中且非 0 |
| `BindAddress` / `Port` | `127.0.0.1` / `24457` | 本节点监听地址与端口 |
| `Secret` | 空 | 预共享密钥（PSK），启用时至少 32 字节；所有节点必须一致 |
| `Nodes` | `[]` | 集群静态成员列表，每项含 `NodeId`、`Address`、`Port`；必须包含本节点 |
| `Datasets` | 七个内置库 | 参与同步的数据集名称：内置 SQLite 数据集为 `data:<数据库文件名去掉 .db>`（如 `data:settings`，旧配置裸名 `settings` 会自动规范化），JSON 数据集填 `json:cdk` / `json:notice` / `json:script` / `json:playerdata`（需显式添加，不在默认列表中） |
| `PlayerShards` | `64` | 玩家租约的分片数量，按 `xuid` 哈希到分片 |
| `Tree.MaxDepth` / `Tree.MaxChildren` | `3` / `8` | 分发树的最大深度与单节点最大子节点数 |
| `Election.HeartbeatMs` | `500` | 主服心跳间隔（毫秒） |
| `Election.ElectionTimeoutMinMs` / `MaxMs` | `1200` / `2400` | 选举超时下限与上限（毫秒） |
| `Election.LeaseTtlMs` | `3000` | 主服租约与树广播周期（毫秒） |
| `Journal.RetentionHours` / `MaxEntries` | `72` / `200000` | 变更日志保留小时数与最大条数 |
| `Transport.FlushIntervalMs` | `50` | 发送队列刷出间隔（毫秒） |
| `Transport.BatchBytes` | `262144` | 单个变更批次的字节预算 |
| `Transport.MaxFrameBytes` | `8388608` | 单个加密帧的最大字节数，超过即拒收 |

部署要求：

1. 所有节点的 `Secret`、`Nodes` 列表必须完全一致，`NodeId` 与监听端口互不重复；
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
- `SyncRuntime::start()` / `stop()` / `shutdown()`：由插件在 `enable`、`disable`、`unload` 阶段驱动；
- `ISyncSource` / `SyncSourceRegistry`：按数据源类型注册同步源；`sqlite`（`SqliteSyncSource`）与 `json`（`JsonSyncSource`）共用 `SyncService` 的选举、分发、快照与日志水位流程；
- JSON 接入点：`ScriptStorage::store` 调用 `jsonhook::trackScript` 绑定 `storage` / `playerdata` 文件；`CdkPlugin` / `NoticePlugin` 在 `load()` 前调用 `jsonhook::trackFile` 绑定 `cdk.json` / `notice.json`；`JsonStorage` 的 `load()` / `save()` / 析构分别触发 `onLoad` / `onSave` / `onDestroy` 钩子（均在释放文件自身锁后调用）。

## 7. 安全传输

- **握手**：客户端与服务端各自发送 `Hello{version, nodeId, nonce32}`，双方用 PSK 计算 `HMAC-SHA256(PSK, "LOI-SYNC" || nonce_n || nonce_m)` 派生会话密钥，并互发 `authTag` 校验对端身份；任一环节失败即断开。
- **加密与认证**：握手后的每个帧为 `[u32 type][u64 seq][ChaCha20 密文][32B HMAC-SHA256]`，采用 Encrypt-then-MAC；收发方向使用各自独立的加密与 MAC 密钥。
- **防重放**：每帧 `seq` 必须严格等于上次接收序号 + 1，重复、乱序或篡改（MAC 不匹配）的帧直接拒绝并断连。
- **长度限制**：单帧超过 `Transport.MaxFrameBytes` 会被拒绝；发送队列带有背压等待，队列积压时不会无界占用内存。

## 8. 运维与排查

每个启用同步的数据集内会创建五张同步系统表（无需手动维护）：

| 表 | 内容 |
| --- | --- |
| `_sync_journal` | 本地产生的逻辑变更日志（`origin, seq, hlc, payload`） |
| `_sync_cells` | 单元格级 LWW 版本与墓碑（`table, key, col, wall, logic, node`） |
| `_sync_applied` | 各来源已应用的最大连续序号 |
| `_sync_schema` | 各表结构指纹与列描述 |
| `_sync_state` | 库级同步状态（HLC、基线标记等） |

JSON 数据集不使用上述业务库内系统表，统一存放在 `data/sync/json_sync.db`：`js_cells`（槽位 LWW 版本与墓碑）、`js_journal`（逻辑变更日志）、`js_applied`（各来源水位）、`js_state`（HLC 与基线标记）。

关键日志：

- `DatabaseSync node <id> became leader at term <term>`：本节点当选主服；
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
- `SyncStorageTest`：外层事务合并嵌套保存点与回滚丢弃、双库日志收敛与玩家认领、TimeFold 绝对值捕获与应用。

`tests/common/data/sync/JsonSyncTest.cpp` 覆盖 JSON 同步路径：本地 diff 与日志裁剪、CDK `player` / `player_xuid` 并发并集与重复应用幂等、坏数据行跳过且不阻塞 `seq`、journal 同步后快照一致与水位单调推进、`playerdata` 暂存认领与无 xuid 回退键迁移。

按 [测试指南](./testing.md) 以 debug 模式构建服务端目标后，测试会随服务器启动自动运行：

```bash
xmake f -m debug --target_type=server -y
xmake -y
```
