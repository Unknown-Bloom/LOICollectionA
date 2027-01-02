# Database Sync Across Servers

> [!NOTE]
> This article describes multi-server database synchronization (`DatabaseSync`) introduced in LOICollectionA 1.19.0. It supports both SQLite datasets backed by `BlockStore` and four JSON datasets backed by `JsonStorage` (`json:cdk`, `json:notice`, `json:script`, `json:playerdata`).

`DatabaseSync` turns the databases of several servers into a **decentralized-write, eventually consistent** cluster: every node reads and writes locally, the control plane elects a leader through a full Raft-style election, and the data plane distributes logical changes hop by hop along a dynamically built tree. It combines streamlined parts of three mature techniques:

- **Control plane**: pre-vote, terms, randomized election timeouts, persisted `term`/`votedFor`, majority voting, heartbeat lease with quorum confirmation, and leader redirection (full Raft-style election);
- **Data plane**: leader as the tree root, nodes forwarding level by level along parent/child links (hierarchical tree broadcast);
- **Storage layer**: hybrid logical clock + cell-level LWW + delete tombstones (the minimal CRDT set).

## 1. Goals and Boundaries

| Goal | How it is achieved |
| --- | --- |
| Any node can write | Local transactions commit directly without waiting for election or network acknowledgement |
| Convergence after partitions | Each node keeps its own change journal; on reconnect, vector gaps are refilled or a snapshot is sent |
| No physical SQL replication | Only logical rows ("table + canonical row key + column values") are synced, then materialized locally into the block model and side tables |
| Consistent player identity across servers | Licensed `xuid` is the canonical identity; `uuid` is only a local mapping |
| Secure transport | libsodium suite: mutual Ed25519 signatures + ephemeral X25519 ECDHE (PFS) + HKDF-SHA256 (with PSK) + XChaCha20-Poly1305 AEAD, first-use key pinning (TOFU / pinning), anti-replay and automatic key rekeying |
| Low intrusion | Modules keep using `TypedTable` / `TimeFold`; the storage layer captures changes automatically |

Boundaries:

- The `behaviorevent` dataset does not participate in synchronization (event logs are large and strongly local); it is skipped with a warning if configured;
- JSON datasets use the `json:` prefix and must be listed explicitly in `Datasets` (they are not in the default list); unsupported `json:*` names are skipped with a warning;
- The member list is **static configuration**: every node lists all members (including itself) in `Nodes`; runtime membership changes are not supported;
- Synchronization is asynchronous and eventually consistent: local writes take effect immediately and other nodes converge after receiving changes; cross-server linearizable reads are not provided;
- **Full replication, no sharding**: every dataset is replicated in full across the cluster and all nodes share the same logical data. No per-player or per-row shard routing exists; player leases and pushes cover the whole dataset, avoiding invisible data when no read routing exists.

## 2. Architecture Overview

```txt
            Control plane (Raft-style election)         Data plane (tree distribution)
   +----------------------------------+        +------------------------------+
   |  pre-vote / term / timeouts      |        |  leader (tree root)          |
   |  persisted vote / majority votes |        |    |- follower A             |
   |  heartbeat lease / quorum acks / |        |    |    \- follower A1       |
   |  Redirect(leader)                |        |    \- follower B             |
   +----------------------------------+        +------------------------------+
                  |                            |                              |
        elect a unique leader and               any local write -> up the parent chain /
        broadcast heartbeats                    down the subtree
```

### 2.1 Control Plane: Full Raft-Style Election

- Each node is explicitly in one of `Follower`, `PreCandidate`, `Candidate`, or `Leader`; election timeouts are randomized between `ElectionTimeoutMinMs` and `ElectionTimeoutMaxMs`.
- **Persistent state**: `term` and `votedFor` are atomically persisted to `election_state` in the runtime data directory (via `SyncCrypto::writeFileAtomic`) before every change; a restarted node restores this state before participating. A missing file means a fresh state; a corrupt file is logged as an error and blocks starting elections, granting pre-votes/votes, and accepting higher terms instead of silently resetting to 0.
- **Pre-vote**: when a `Follower`, `Candidate`, or `PreCandidate` times out, it enters `PreCandidate` and sends `PreVoteRequest` for `term + 1` carrying its log-freshness key `{latest observed HLC, max applied/local seq}` and applied vector, without changing `term`/`votedFor` or writing to disk. A voter grants only when it is not `Leader`, has not seen a valid leader heartbeat within `ElectionTimeoutMinMs`, the prospective term is greater than its current term, and the candidate log key is not behind its own; `PreVoteResponse` carries an Ed25519 signature over `(prospective term, candidate)`. Pre-votes are not remembered per voter. After a pre-vote majority the candidate starts a real election at that prospective term (a single-node cluster starts the real election and wins directly).
- **Real vote**: a `Candidate` persists `{term, votedFor = self}` and sends `VoteRequest` with its self-vote proof, log key, and applied vector; voters validate identity, `nodeId == sourceNode`, the candidate self-vote proof, and log freshness, persist a higher term before stepping down to `Follower`, and vote at most once per term for a candidate (persisting `{term, candidate}` and resetting the election deadline before granting). Affirmative `VoteResponse` messages carry an Ed25519 signature over `(term, candidate)`; only a `Candidate` counts valid same-term votes, and upon quorum it becomes `Leader` and attaches all `VoteProof` entries to heartbeats.
- **Heartbeats and lease**: the `Leader` periodically broadcasts `Heartbeat` carrying quorum vote proofs; receivers verify leader identity and proofs, persist and step down on a higher term before adopting the new leader, while a same-term `Leader` ignores foreign heartbeats. The `Leader` refreshes `lastQuorumAt` when deduplicated heartbeat ack nodes plus itself reach quorum; if more than `Election.LeaseTtlMs` passes without quorum confirmation, it logs `stepped down ... (quorum lost)` and becomes `Follower`. `isLeader()`, `leaderKnown()`, `leaderId()`, and Fence handling check lease expiry immediately.
- When a follower receives a control request that needs the leader, it returns `Redirect(leaderId)` pointing to the current leader; after a connection is established, both sides exchange `Ready`, table schemas, and applied vectors. `Ready` only validates identity and no longer rewrites term or leader information; leader discovery happens through proof-carrying `Heartbeat` messages.
- An odd number of voting nodes is recommended so partitions can still form a majority; the runtime logs a warning when the voter count is even.

### 2.2 Data Plane: Static Spine Tree and Flooded Batches

The data plane no longer relies on a leader-pushed `TreeUpdate`. Instead, nodes are ordered by `NodeId` and arranged into a fixed B-ary spine tree (`Spine.Fanout`, default 5; a 30-node cluster has height 2):

- `SyncTopology` derives each node's parent, children and backup-parent candidates; steady state keeps links only to parent and children, so a node holds at most `Fanout + 1` connections;
- Local commits are sealed by workers into `OriginBatch` records (at most 128 leaves / 256 KiB, Merkle root plus Ed25519 header signature) and carried in `Pack` frames (whole-pack XChaCha20-Poly1305 AEAD) flooded along tree edges;
- Control messages (election, heartbeat, Fence, digest) and routed unicasts (`RequestRange`, `SpineAttach`, snapshot page requests) compute the next hop on the static tree; flooding uses TTL plus LRU dedup keyed by `(source, msgId)`, and backup/temporary parents restore connectivity when the primary parent is unreachable;
- Neighbours periodically exchange `Vectors`; gaps are repaired through `RequestRange` or per-origin signed snapshots (`SnapshotManifest` + paged `SnapshotPage`), while digest mismatches trigger anti-entropy repair.

### 2.3 Conflicts and Convergence

- Each dataset maintains an independent change journal, where `(origin, seq)` uniquely identifies a `ChangeSet`; `seq` increases strictly per origin.
- A receiver applies only changes with `seq == applied + 1`; duplicate or stale `seq` values are ignored idempotently. Changes that arrive early are buffered while the missing range is requested from the peer.
- A whole `ChangeSet` is applied atomically inside one local SQLite transaction, so no partial application state is visible.

### 2.4 Internal Modules, Locking and asio Event-Driven Runtime

`SyncService.cpp` keeps only the `SyncService` facade, the `Impl` composition root and `start`/`stop`. Internals live under `src/LOICollectionA/data/sync/internal/`:

| File | Responsibility |
| --- | --- |
| `SyncService.cpp` | Facade, composition root, identity/trust store loading and lifecycle |
| `SyncCore.{h,cpp}` | Runtime context, config, `SpineTopology`, `FloodDedup`, worker pool and I/O threads |
| `SyncTopology.{h,cpp}` | Static B-ary spine tree: parent/children/neighbours/backup/next hop/max hops |
| `SyncFrame.{h,cpp}` | Frame helpers, `Connection` (`asio::strand`, three-priority send queues, write timer, secure session) |
| `SyncLink.{h,cpp}` | Async accept/connect, handshake, connection table, flood/routed/reply sends, send queues and read deadlines |
| `SyncControl.{h,cpp}` | Full Raft-style election (pre-vote, persisted `term`/`votedFor`, log-freshness comparison, heartbeat lease with quorum confirmation, leader step-down), heartbeat aggregation, trim advice, player Fence prepare/promise/grant coordination and persistence |
| `SyncData.{h,cpp}` | `Pack` verification, ordered per-`(dataset, origin)` batch apply, Merkle batch cache, vectors/gap repair, snapshot materialization and paged install, digest repair, journal trimming |

**Concurrency model**: a fixed set of I/O threads (`Transport.IoThreads`) runs the `io_context`, and each connection has its own `asio::strand` serializing reads, writes and callbacks. Signature verification, batch application and snapshot staging run on an `asio::thread_pool` (`Transport.WorkerThreads`). Control messages are dispatched on the I/O thread; data-plane `Pack` frames and snapshot pages are handled on workers. Each dataset has a serialized apply stripe (`SyncData::stripeFor`) so batches for the same dataset commit sequentially.

**Queueing and timeouts**: send queues are guarded by `Connection::sendMutex` and split into control (reserved 256 KiB), data and snapshot priorities; data and snapshot share `Transport.QueueBytes`. Writes are monitored against `Transport.WriteStallMs`, reads against the absolute `Transport.FrameDeadlineMs`. Dataset locks are never held while taking connection locks or sending network messages; sends and dirty marks happen after releasing dataset locks.

## 3. Consistency Model

### 3.1 Logical Change Journal

Synchronization does not copy physical blocks or SQL rows (`BlockId` is locally auto-incremented and side-table names embed local root block IDs, which mean nothing across databases). Instead, it records logical row changes:

| Field | Description |
| --- | --- |
| `table` | Logical table name (`TypedTable` type name or `@timefold:<name>`) |
| `key` | Canonical row key (see section 4) |
| `kind` | `Upsert` insert/update, `Delete` delete (tombstone), `Clear` clear table |
| `cells` | List of modified columns as `BlockProp` (column index + value) |

Capture happens when the outermost `WriteBatch` commits, inside the same SQLite transaction as the business data: before commit, the merged `ChangeSet` is appended to `_sync_journal`, and `_sync_applied` plus the HLC state are updated; a rollback discards the whole batch. Nested transactions (SAVEPOINT) only merge into the outer buffer and produce no separate journal entry. Remote data application runs under `ApplyGuard`, so applying a change is never captured again.

### 3.2 HLC and Cell-level LWW

- Each dataset maintains a hybrid logical clock `Hlc{wall, logic}`: local writes advance the wall clock, and receiving a remote change calls `observe` to take the maximum and advance, preserving causality even under physical clock skew.
- Conflict granularity is the **cell**: `_sync_cells(table, key, col)` stores the version `CellVersion{wall, logic, node}` of the latest write, ordered lexicographically by `wall -> logic -> node`; the greater one wins.
- Deletes are recorded as tombstones with `col = -1`; a row reappears if a later cell update carries a version greater than the tombstone. `Clear` is handled with a per-table clear version.
- Because comparison is per cell, two servers updating different columns of the same row merge instead of overwriting each other as a whole row.

### 3.3 Ordering, Idempotency and Deduplication

- `_sync_journal(origin, seq, hlc_wall, hlc_logic, payload)` stores the originally encoded `ChangeSet`, serving both as a resend source and as the basis for a new node to catch up.
- `_sync_applied(origin, seq)` records the largest contiguous sequence applied from each origin; changes with `seq <= applied` are dropped, making duplicate delivery and reconnects idempotent.
- The data plane applies changes serially per origin; a node forwards a change to its children only after applying it, avoiding out-of-order propagation.
- **ChangeSet author signature**: every `ChangeSet` carries a 64-byte Ed25519 signature over a domain-separated payload of the dataset name, `origin`, `seq`, HLC and every row (cells, row-level origin/HLC and per-cell `CellVersion`). The writer signs with its `SyncRuntime` identity, relays forward the signature untouched, and receivers verify it against the pinned public key of `ChangeSet.origin`; missing, mismatching or unpinned keys cause the batch to be dropped. An `origin` therefore cannot be impersonated by another node, and a signature cannot be replayed across datasets.

### 3.4 Snapshots and Journal Trimming

- When a node is too far behind and the needed range has already been trimmed, it locates the direct connection for the missing `origin` and sends `SnapshotRequest` only to that node (`origin` names the requested origin). That node streams the current cells **belonging to its own `origin` only** in chunks as `SnapshotBegin -> SnapshotChunk -> SnapshotEnd`; snapshot rows are also merged by cell-level LWW and applied idempotently. Gaps for an offline origin are filled once it comes online.
- **Paginated snapshots and streaming send**: `ISyncSource` exports snapshots page by page through `snapshotPage(dataset, onlyOrigin, afterKey, limit)` using an opaque `(table, key)` keyset cursor, stably ordered by table name and row key and returning the live rows and tombstones of that `origin` (SQLite and JSON behave the same; `nextKey` is opaque to callers); an empty page or a page shorter than the limit ends the stream. `handleSnapshotRequest` pulls one page at a time, splits it by the `SnapshotChunk` row/byte budget and sends each chunk immediately, keeping memory at O(page). SQLite loads versions in a batch for the live keys of the current page and merges tombstones with live rows in one `key` order without duplicates or omissions.
- **Snapshot session state machine and origin ownership**: a receiver accepts `SnapshotBegin` only after it has issued a `SnapshotRequest` to the peer owning the missing `origin` (`origin` must equal the peer's identity), binding the session to a random token; subsequent `SnapshotChunk` and `SnapshotEnd` frames must carry the same token, the same `origin` and an active receiving session, otherwise they are rejected with throttled warnings. Chunk `ChangeSet.origin`, row-level `origin` and every cell's `CellVersion.node` must equal the serving peer's `conn->nodeId`; Upsert rows must have exactly as many `versions` as `cells`, delete rows must carry no cells or versions, and HLCs may not lead the local window. The `applied` vector in `SnapshotEnd` only accepts entries whose `origin` equals the peer's identity, and each entry is written atomically at session completion only when backed by an origin-signed `ChangeSet` with the same dataset, `origin` and `seq`; unproven entries are ignored with throttled warnings. Sessions expire after 30 seconds without progress so a fresh request can be issued.
- **Snapshot chunk signature and own-origin restriction**: every `SnapshotChunk` `ChangeSet` is signed by the serving peer's node identity over a domain-separated payload containing the dataset name, `origin`, HLC and all rows; the receiver verifies each chunk against the pinned public key of `conn->nodeId` and rejects unsigned, invalid or unpinned chunks wholesale with throttled warnings. Each node only exports snapshots for its own `origin` (a `SnapshotRequest.origin` that differs from its identity is rejected outright), so even a malicious node signing a chunk with its own valid key is rejected wholesale when any cell/row `origin` or `CellVersion.node` does not belong to the provider; it cannot forge other origins' cells or rows through snapshots.
- **Snapshot watermark proof**: `SnapshotEnd.changeSets` carries a watermark proof for the provider's own `origin` (a signed `ChangeSet` issued by that `origin`); the receiver verifies it against the pinned public key of `origin` and accepts a proof whose `seq` is less than or equal to the watermark claimed by `applied` (when only a floor exists and no physical journal entry remains, `seq` is the floor value and `rows` is empty). After verification the watermark advances only to the `seq` covered by the signed proof, without journaling the empty proof (so it cannot be forwarded as a regular change and let other nodes skip snapshot data); `applied` entries whose `origin` differs from the peer's identity are ignored outright. The provider no longer reads a journal entry or forges a checkpoint: proofs come only from the `origin` floor in `_sync_compaction` combined with the greater of the local applied sequence; no proof is fabricated when no floor is persisted. A provider cannot forge another `origin`'s signature, so a single malicious node cannot use `SnapshotEnd` to suppress other origins' increments or freeze their watermarks.
- **Compaction floor**: each dataset persists a per-`origin` floor in `_sync_compaction(origin, seq, wall, logic)` (JSON datasets use the `floor:<origin>` metadata key in `js_state`). The semantics are that every journal entry with `seq <= floor.seq` for that `origin` has been deleted and is represented by the current business table state plus retained versions/tombstones. A floor is written only during trimming, in the same transaction as the journal deletion; its `(wall, logic)` is taken from the deleted entry with the largest sequence number.
- **Journal trimming**: the leader periodically trims and computes for each `origin` a safe watermark `safe` as the minimum applied sequence across itself and all participating nodes. Only online nodes and offline nodes still inside the `Journal.OfflineGraceMinutes` grace window participate in `safe` (online or in-grace nodes that have not reported yet count as 0); offline nodes beyond the grace window do not block trimming and their lagging state is logged, while `OfflineGraceMinutes = 0` means offline nodes block trimming forever. The trim target is the greater of: the trim portion of entries whose `wall` is older than `now - Journal.RetentionHours` (bounded by `safe`); and, when an `origin` exceeds `Journal.MaxEntries` entries, forcibly keeping only the newest `MaxEntries` entries regardless of offline nodes (the overflow is covered by snapshots). Trimming deletes entries with `seq <= target` and advances the floor; it no longer retains the latest entry as an anchor.
- **Version table GC and guard**: `retentionHlc = min(floor (wall, logic) across all seen origins)`; GC is skipped for the round whenever any known `origin` lacks a floor (conservative). Version rows for every column of a currently live row are retained, together with tombstones still needed for LWW comparison; reclaimable are `_sync_cells` rows whose `(tbl,key)` no longer exists in the current business table (or whose column is no longer in the schema) and whose `(wall,logic) <= retentionHlc`. Applying a remote write drops it as a stale write on a compacted tombstone and counts it in `staleRejected` when no local version record exists for that cell and the incoming `(wall,logic) < retentionHlc`.
- **Bulk version preload on apply**: `applyChangeSet` first groups all row keys in the batch by table, preloads versions in bulk through `SyncJournal::readCellVersionsBatch` (a fixed 500-placeholder `IN` query executed in chunks), and then decides LWW and stale-write guards row by row in memory while still writing `_sync_cells` cell by cell; multiple rows of the same table in one batch (including repeated keys and TimeFold rows) share and update the in-memory version map, and the row-by-row version query path is removed. `_sync_cells` has a `(tbl, key)` index backing bulk version reads and snapshot page loads.
- **Incremental handling of trimmed ranges**: `Vectors` carries each `origin`'s `floorSeq`; when `pushDelta` or `checkSnapshotNeed` sees a peer's applied sequence below the floor, it triggers a snapshot request for that `origin` directly; `handleRequestRange` returns a gap error and re-sends `Vectors` for requests with `from <= floor.seq`, making the peer fall back to a snapshot instead of silently returning an empty result.

### 3.5 Aggregate Tables (TimeFold)

TimeFold tables are registered with the sync layer as `@timefold:<name>`, with bucket keys as row keys. With synchronization enabled:

- Native incremental SQL (`col = col + delta`) becomes "read current value, then write the absolute value" on the capture path, so every change carries a complete absolute value instead of a relative delta;
- Remote application writes that absolute value directly under LWW, so concurrent accumulation across servers is not amplified by duplicate application;
- TimeFold registers its schema automatically on `open`, requiring no changes in business modules.

### 3.6 Observability and Metrics

`SyncRuntime` maintains in-process atomic counters, and `SyncRuntime::metrics()` returns a `SyncMetrics` snapshot: `applyRows` (rows applied that actually changed local state), `applySkipped` (rows skipped after losing LWW/tombstone comparison), `staleRejected` (rows dropped below the compaction retention floor; also kept per dataset in `DatasetState::staleRejected`), `policyRejected` (remote rows rejected by table policy), `journalTrimmed` (journal entries deleted by trimming), `cellGcRows` (rows removed from `_sync_cells` by GC), `snapshotRowsSent` / `snapshotRowsReceived` (rows sent/received in snapshot chunks), `verifyFailures` (failed handshake/ChangeSet/snapshot signature or identity verifications), `rateLimited` (ingress token bucket, concurrent handshake limit, and snapshot request throttle hits), `lastApplyLagMs` (clamped positive difference between local time and HLC wall when the latest remote ChangeSet was received), `lwwOverwrites` (cells where a remote version from a different node replaced an existing cell, exposing silent LWW overwrites), `snapshotBytesSent` / `snapshotBytesReceived` (snapshot page bytes sent/received), `repairThrottled` (page-request rounds deferred by `Repair.MaxInboundSnapshotBytesPerSecond`), plus per-dataset fields in `datasets`: `applied` (maximum local applied seq across origins), `floors` (number of origins with compaction floors), `journalEntries` (estimated count of existing journal range entries), `cellRows` (current `_sync_cells`/`js_cells` row count), and `appliedVector` / `floorVector` carried for diagnostics. `SyncRuntime::diagnostics()` renders a single line of text (`Text`) or a single line of JSON (`Json`) according to `Diagnostics.Format`, containing all global counters and each dataset's vectors, floors, journal entry count, and cell row count; `diagnosticsJson()` always returns JSON for log collection or external scraping.

After startup, `DatabaseSyncDriver` logs `diagnostics()` every `Diagnostics.IntervalSeconds` (default 60 seconds). When `verifyFailures` or `rateLimited` increases, or `lastApplyLagMs > LagWarnMs`, it logs an alert once; alerts are throttled by `Diagnostics.AlertThrottleSeconds`, and the thread is woken through a condition variable and joined in `stop()`/`shutdown()`.

`SyncRuntime::explainRow(dataset, table, key)` returns a `RowExplanation`: dataset/table/key, whether the row is a tombstone and its `tombstoneVersion`, and for every column with a value or version a `ColumnExplanation{column, value, version, hasVersion}`. The SQLite source reads the current materialized row and `_sync_cells` versions (including the `col = -1` tombstone); the JSON source reads the `js_cells` slot's `tag`/`value`, version, and tombstone, which helps diagnose "why did this value win". `ISyncSource::cellCount()` and `explainRow()` are source extension points whose defaults return 0 and unsupported respectively.

### 3.7 Synchronizable Table Policies and Design Constraints

`SyncTablePolicy` defaults to `Lww` and can be declared either through configuration `DatabaseSync.Policies` (each entry has `Dataset`, `Table`, and `Policy` set to `Lww`, `SingleWriter`, `KeyOwner`, or `LocalOnly`) or in code via `SyncRuntime::setTablePolicy(dataset, table, policy)`. `tablePolicy()` queries the current policy, and `tableOwner(dataset)` is fixed to the ID of the first node in `Nodes` (falling back to this node's `config.nodeId` when the list is empty); the rule does not change across elections.

- `LocalOnly`: the capture path (SQLite `recordRow` and JSON `commitLocalRowsLocked`) skips the table entirely, writing no journal entry and producing no `ChangeSet`; the apply path rejects remote rows for the table and increments `policyRejected` (local capture skips are not counted).
- `SingleWriter`: the apply path accepts only rows whose effective writing origin `row.origin` (or `ChangeSet.origin`/version node when the row has no `origin`) equals the table owner, rejecting and counting others in `policyRejected`. Capture and JSON local commits likewise reject non-owner local writes (rolling the transaction back and incrementing `policyRejected`). Snapshot rows carry the snapshot provider's `origin`, so snapshots for `SingleWriter` tables should be served by the owner.
- `KeyOwner`: derives a unique owning node per row from `(dataset, table, key)` over the configured `Nodes` using rendezvous hashing (the result is independent of node order and identical on every node); `SyncRuntime::rowOwner(dataset, table, key)` exposes the owner. Capture and JSON local commits allow writing a row only on its owner, otherwise rolling back and incrementing `policyRejected`; the apply path accepts only rows whose effective writing origin equals the row owner, rejecting and counting others in `policyRejected`. Every row has a single writer at any time, eliminating LWW overwrites and lost updates; this suits per-row shared mutable state such as balances, inventory, and orders, but requires routing writes to the owner and restricts a transaction to rows owned by the local node (`l:<nodeId>:...` local rows follow the same rule, so `KeyOwner` tables should use stable cross-node keys such as `x:<xuid>` or a business unique key).
- `Lww`: applies cell-level LWW and tombstone rules from section 3.2 with no additional restriction.

Design constraints for synchronizable tables:

- **No non-commutative writes**: replication carries final absolute values. Business code must not expose `col = col + delta`, `max(col, x)`, or other order- or execution-count-dependent relative writes to the sync layer (TimeFold already rewrites these to absolute values during capture). Model accumulation as independent event rows or maintain it under a single writer.
- **Use single writer or reservations for money/inventory**: balances, stock, and currency must be declared `SingleWriter` and written only by the owner, declared `KeyOwner` and routed to the row owner, or use reservations/ledgers (deduct a local reservation first, then write an absolute value) so concurrent LWW overwrites cannot oversell or lose updates.
- **Unique-key conflict winner rule**: when different nodes insert the same canonical row key concurrently, no business-level merge occurs; cell-level LWW decides per cell, and the larger version `(wall, logic, node)` wins (`wall`, then `logic`, then `node`). Unique-key/index constraints are a business-layer responsibility, and the losing insert may be represented by the winning value after convergence.
- **When to use each policy**: `SingleWriter` suits globally single-owned switches or whole-table single-writer tables; `KeyOwner` suits per-row shared mutable state that must not lose updates (balances, inventory, orders, counters); `LocalOnly` suits local caches, logs, and node-local state; `Lww` suits commutative independent fields (player profiles, notices, set membership). Policies constrain only the sync layer and do not replace business transactions or authorization checks.


## 4. Identity Model (XUID)

Player UUIDs are generated from each server's world save and are not unique across servers, so the sync layer uses the `xuid` provided by BDS licensed login as the canonical cross-server identity; `uuid` stays local.

### 4.1 Extended xuid Columns

- Player-related tables append optional columns at the **end** of the enum while keeping `Version` unchanged, so existing databases remain compatible: a column-count change only marks `schemaDirty`, rebuilds the side table, and preserves existing data;
- Player primary tables append a `xuid` column (e.g. `Wallet`, `Mute`, `Language`, `Notice`, `Pvp`, `Tpa`, `Chat` title table, etc.);
- Columns referencing players append a paired `<column>_xuid` column (e.g. `author_xuid`, `target_xuid`, `owner_xuid`, `buyer_xuid`, `seller_xuid`, `sender_xuid`, `data_xuid`, etc.);
- When writing a row, if the `xuid` column is missing, the storage layer looks up the local identity store by row key and fills it in automatically; `*_xuid` columns are filled by looking up the value of the corresponding source column. If no mapping exists they stay empty—there is no hard dependency.

### 4.2 Canonical Row Keys and Player Claiming

For player primary tables with a `xuid` column, journal row keys follow these rules:

| Key form | Meaning |
| --- | --- |
| `x:<xuid>` | Canonical player row with a known xuid, unique across servers |
| `l:<nodeId>:<rowKey>` | Local row without a known xuid, valid only on this node |
| Raw row key | Non-player tables (records, references, market items, etc.) using their natural key |

When a player joins a server for the first time, the `PlayerJoinEvent` callback records the `uuid <-> xuid` mapping and calls `SyncRuntime::claimPlayer`:

1. If a `x:<xuid>` row already exists in that table, it is merged into the local UUID row (existing local values are preserved, missing columns are filled from the canonical row), and the canonical row is then removed;
2. The local UUID row continues to be written and synchronized like a normal local row;
3. Offline and simulated players do not take part in identity binding; data without a known xuid still syncs under its local key without loss.

### 4.3 Local Identity Store

`data/sync/identity.db` is a per-node SQLite file storing the `local_uuid <-> xuid` mapping and player names. It is **never** replicated to other nodes; each node accumulates its own mappings as players join.

## 5. Configuration

`ServerConfig.DatabaseSync` lives in `config.json`. When disabled (`Enabled: false`), no sync threads start and no sync tables are written.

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

| Field | Default | Description |
| --- | --- | --- |
| `Enabled` | `false` | Whether database sync is enabled |
| `NodeId` | `1` | Unique ID of this node; must appear in `Nodes` and be non-zero |
| `BindAddress` / `Port` | `127.0.0.1` / `0` | Listen address and port of this node; bound to loopback by default, so multi-host deployments should set an internal address (e.g. `10.0.0.3`) or `0.0.0.0` with firewall source restrictions; `Port: 0` derives `24457 + NodeId - 1` automatically (NodeId up to 41079) |
| `Secret` | empty | Pre-shared key (PSK) factor; at least 32 bytes when enabled and it must pass an entropy check (at least 10 distinct characters and Shannon entropy >= 3.5, otherwise startup is refused); identical on all nodes. Generate a high-entropy value with `openssl rand -hex 32` |
| `TrustOnFirstUse` | `true` | Allow pinning a peer's public key on first verified handshake (signature + PSK); when `false`, only keys in `Nodes.PublicKey` or `trusted_nodes.json` are accepted |
| `HandshakeTimeoutMs` | `8000` | Per-frame stall budget during the handshake in ms (config must be >= 1000; the effective value is min(value, 800)), slow trickles cannot extend it |
| `MaxConcurrentHandshakes` | `64` | Maximum simultaneous in-progress handshakes; excess connections are closed immediately |
| `HandshakeClockSkewMs` | `60000` | Maximum allowed handshake timestamp skew in ms; out-of-window timestamps and replayed nonces are rejected |
| `MaxHlcSkewMs` | `60000` | Maximum allowed wall-clock offset of remote change HLCs in ms; out-of-window batches are rejected to prevent clock poisoning (0 disables) |
| `Nodes` | `[]` | Static cluster membership; each entry has `NodeId`, `Address`, `Port`, and optional `PublicKey` (64 hex chars of peer Ed25519 key); a missing or `0` `Port` derives `24457 + NodeId - 1`, and a missing local entry is appended automatically (address taken from `BindAddress`; `0.0.0.0` becomes `127.0.0.1`) |
| `Datasets` | seven built-in databases | Dataset names to synchronize: built-in SQLite datasets as `data:<file stem>` (e.g. `data:settings`; legacy bare names like `settings` are normalized automatically), JSON datasets as `json:cdk` / `json:notice` / `json:script` / `json:playerdata` (must be added explicitly; not in defaults); replicated in full without sharding |
| `Tree.MaxDepth` / `Tree.MaxChildren` | `3` / `8` | Retained fields, only validated as positive; the data-plane topology is driven by `Spine.Fanout` |
| `Election.HeartbeatMs` | `500` | Leader heartbeat interval (milliseconds) |
| `Election.ElectionTimeoutMinMs` / `MaxMs` | `1200` / `2400` | Lower and upper bounds of the election timeout (milliseconds) |
| `Election.LeaseTtlMs` | `3000` | Leader lease in milliseconds: if the leader cannot confirm a heartbeat-ack majority within this window it logs `(quorum lost)` and steps down |
| `Journal.RetentionHours` / `MaxEntries` / `OfflineGraceMinutes` | `72` / `200000` / `30` | Journal retention in hours, maximum entries per dataset (forced trim keeps the newest entries), and the grace window in minutes before offline nodes stop blocking trimming (0 means offline nodes always block trimming) |
| `Transport.BatchBytes` | `262144` | Byte budget of one change batch |
| `Transport.MaxFrameBytes` | `8388608` | Maximum size of one encrypted frame in bytes; larger frames are rejected |
| `Transport.BatchWindowMs` | `2` | Maximum wait before sealing a local batch (ms); full batches seal immediately |
| `Transport.MaxBatchLeaves` | `128` | Maximum leaves per `OriginBatch` (hard limit 128) |
| `Transport.PackBytes` | `1048576` | Maximum plaintext size of one `Pack`; must not exceed `MaxFrameBytes - 256` |
| `Transport.IoThreads` / `WorkerThreads` | `2` / `4` | asio I/O thread count and verification/apply worker count |
| `Transport.QueueBytes` | `4194304` | Per-connection send queue limit shared by data and snapshot priorities (control keeps a 256 KiB reserve) |
| `Transport.FrameDeadlineMs` / `WriteStallMs` | `5000` / `5000` | Absolute per-frame read deadline and write-stall disconnect threshold (ms) |
| `Transport.DurableWrites` | `true` | Retained field, only mapped from configuration; SQLite durability is configured centrally by `ConnectionPool` |
| `Spine.Fanout` / `MaxHops` / `FloodDedupEntries` | `5` / `12` / `4096` | Static spine fan-out, hop/flood TTL limit and flood dedup LRU capacity |
| `Repair.DigestIntervalSeconds` | `300` | Digest exchange period (seconds); 0 disables |
| `Repair.SnapshotPageBytes` / `SnapshotStageBytes` | `262144` / `67108864` | Snapshot page target size and per-snapshot staging limit |
| `Repair.SnapshotResumeWindowMs` / `MaxInboundSnapshots` | `600000` / `2` | Staging retention after interruption (ms) and concurrent inbound snapshot limit |
| `Repair.MaxInboundSnapshotBytesPerSecond` | `0` | Per-node inbound snapshot rate limit (bytes/second, 0 unlimited); a page-sized token bucket with a one-second burst, a single page larger than the budget must wait for a full bucket, deferrals increment `repairThrottled` |
| `Repair.InstallSnapshot` | `true` | Whether per-origin atomic snapshot installation is allowed |
| `PlayerFence.Mode` / `TimeoutMs` / `BatchWindowMs` | `"Off"` / `1500` / `10` | Player write fence mode (`Off` / `BestEffort` / `Quorum`) and timeout; `BatchWindowMs` is reserved and fence requests are currently sent immediately; when enabled, business writes go through the capture-layer check |
| `Diagnostics.IntervalSeconds` / `AlertThrottleSeconds` / `LagWarnMs` | `60` / `300` / `5000` | Periodic diagnostics interval (seconds), minimum throttle between failure/lag alerts (seconds, 0 disables throttling), and apply-lag alert threshold (milliseconds) |
| `Diagnostics.Format` | `"Text"` | Periodic diagnostics format: `Text` for single-line key-value output, `Json` for single-line JSON (fields aligned with `metrics()`, including per-dataset `appliedVector` / `floorVector`) |
| `Policies` | `[]` | Table policy declarations, each `{ "Dataset": "...", "Table": "...", "Policy": "Lww" | "SingleWriter" | "KeyOwner" | "LocalOnly" }`; equivalent to code `setTablePolicy`, see section 3.7 |

Deployment requirements:

1. All nodes must share the same `Secret` and `Nodes` list, with unique `NodeId` values and listening ports; for multi-host deployments every node may keep the same config and only change `NodeId` and `BindAddress` (set to that host's internal address; leave `Port` at `0`), where `Nodes` entries usually need only `NodeId` and `Address` since ports derive as `24457 + NodeId - 1`, and the local entry may be omitted; view each node's public key in the startup log line `DatabaseSync node Ed25519 public key: <hex>`;
2. TCP ports must be reachable between nodes; binding `BindAddress` to an internal address or restricting sources with a firewall is recommended;
3. Keep the same `datasets` list (including enabled `json:*` datasets) on all nodes; an odd number of voters is recommended;
4. Back up the `data` directory before enabling it for the first time. Existing data on each node is merged by cell-level LWW through journals or snapshots during the first sync, so whole databases are not wiped.

### 5.1 JSON Dataset Synchronization

The four JSON datasets reuse the same election, tree distribution, anti-echo, snapshot, and watermark protocols (`ChangeSet` / `RowChange`). `JsonSyncSource` (`kind = "json"`) handles persistence and merging, storing its state in a separate `data/sync/json_sync.db` without changing the original JSON files or adding reserved keys:

| Dataset | Logical file | Source | Player identity rules |
| --- | --- | --- | --- |
| `json:cdk` | `cdk.json` | CDK plugin (`ConfigPath/cdk.json`) | New parallel array `player_xuid`; redemption deduplication checks both `player` (uuid) and `player_xuid` (xuid); legacy entries without `player_xuid` keep working |
| `json:notice` | `notice.json` | Notice plugin content (`ConfigPath/notice.json`) | Content has no player identity; per-player "close" flags live in `NoticeTable` in the `data:settings` dataset (already has `xuid` and syncs with `data:settings`) |
| `json:script` | `storage/script-<script id>.json` | Script `storage` namespace (`data/script/storage/`) | Isolated per script; no player identity |
| `json:playerdata` | `playerdata/<owner>/script-<script id>.json` | Script `playerdata` namespace (`data/script/playerdata/`) | `<owner>` is `x-<xuid>` (when xuid is known) or `l-<nodeId>-<uuid>` (local fallback); local folder name `player-<uuid>` is unchanged |

Merge and conflict rules:

- **JSON Pointer slots + LWW**: JSON is flattened into slots keyed by JSON Pointer (RFC 6901, `~` escaped as `~0` and `/` as `~1`). Plain objects recurse per field; plain arrays treat each direct element as an atomic slot; scalars and empty containers are leaf slots. `save()` only emits `Upsert` / `Delete` for slots that differ from the local baseline with contiguous `seq` and HLC values, so untouched keys do not refresh timestamps.
- **Deterministic materialization (no tombstone residue)**: reads and materialization depend only on the final per-slot LWW state in `js_cells` (ordered by `wall, logic, node`). Subtrees shadowed by tombstones or scalars never appear, and neither `null` holes nor tombstone keys leak into files. Changes commit in a single SQLite transaction and split into batches with strictly contiguous `seq` (at most 256 rows and 1 MiB each).
- **CDK redemption set union**: `player` and `player_xuid` arrays under each top-level CDK entry are treated as **sets**, stored as independent percent-encoded member slots (`tag=2`). When two players redeem the same non-personal CDK concurrently on different servers, both `player` and `player_xuid` entries are preserved rather than overwriting each other (materialized arrays are deduplicated and sorted by element dump).
- **playerdata stashing and claiming (optional xuid second identity)**:
  - Data for a known `xuid` is keyed by `x-<xuid>`. When `IdentityStore` knows the matching local `uuid`, it is materialized immediately into `data/script/playerdata/player-<uuid>/script-*.json` and live `JsonStorage` instances are updated.
  - If no `xuid → uuid` mapping is known yet, rows stay in the slot table of `json_sync.db` (logical staging, no extra player directories). On player join (`claimPlayer`), staged `x-<xuid>` data merges with existing files in `player-<uuid>` and any local fallback `l-<nodeId>-<uuid>` data (remote top-level keys override same-named keys; local-only keys are kept), the merged result is broadcast as a local change, and local fallback keys are cleaned up.
  - Players without a recorded `xuid` sync under `l-<nodeId>-<uuid>` without requiring `xuid`; once an `xuid` is recorded and claimed, data migrates to the canonical `x-<xuid>` key.
- **Write-back and anti-echo**: applying remote changes writes through `JsonStorage::writeSynced` (atomic file replace plus in-memory update, without firing the `save()` capture hook) and refreshes the baseline so incoming state is never re-broadcast as a local edit. `JsonStorage` saves use temp-file + atomic rename.
- **Validation and bad-row isolation**: rows are validated per row inside the transaction (dataset name, logical-file whitelist shape, pointer length/depth, `tag` range, per-value size ≤ 1 MiB, JSON validity). **Invalid rows are logged and skipped**, while the `origin`'s `seq` and watermarks still advance (forwarded as filtered/empty-row journal entries), so a single bad row never blocks subsequent changes from that origin. Only SQLite IO/transaction errors return failure for retry.

## 6. Code Entry Points and Integration

The sync layer lives in `src/LOICollectionA/data/sync/`; modules need no business-code changes:

- `SyncRuntime::getInstance().configure(config, dataDir)`: validates configuration, opens `data/sync/identity.db`, and registers the `sqlite` source;
- `BlockRepository::open`: when `data:<stem>` (or fallback `<stem>`) matches `Datasets`, it calls `mountDataset` automatically, creates the `_sync_*` system tables in the database, and enables capture;
- `TypedTable::open`: registers the table schema and `TypedTableCore` with the runtime for journal capture, snapshots, and remote application;
- `TimeFold::open`: registers the `@timefold:<name>` table;
- Write paths: single-row writes in `TypedTable`, `TypedTableBatch`, `TimeFold`, and `clearTypedTable` all go through `WriteBatch` capture and produce `_sync_journal` entries;
- `SyncRuntime::start()` / `stop()` / `shutdown()`: driven by the plugin in the `enable`, `disable`, and `unload` stages; `SyncRuntime::metrics()` / `diagnostics()` / `explainRow()` and `setTablePolicy()` / `tablePolicy()` / `tableOwner()` provide diagnostics, troubleshooting, and policy APIs; `DatabaseSyncDriver` handles configuration mapping, periodic diagnostics logs, and alert throttling;
- `ISyncSource` / `SyncSourceRegistry`: registers sync sources by kind. `sqlite` (`SqliteSyncSource`) and `json` (`JsonSyncSource`) share `SyncService` election, distribution, snapshot, and watermark flows;
- JSON hooks: `ScriptStorage::store` calls `jsonhook::trackScript` for `storage` / `playerdata` files; `CdkPlugin` and `NoticePlugin` call `jsonhook::trackFile` for `cdk.json` / `notice.json` before `load()`; `JsonStorage::load` / `save` / destructor fire `onLoad` / `onSave` / `onDestroy` after releasing the file mutex.

## 7. Secure Transport

Protocol v2 is built on [libsodium](https://doc.libsodium.org/) primitives (the maintained, third-party-audited NaCl library). Its cryptographic design mirrors TLS 1.3 (`TLS_CHACHA20_POLY1305_SHA256`) while using XChaCha20's 24-byte nonce to eliminate nonce-reuse risk. Custom stream-cipher + HMAC framing and shared single-symmetric-key impersonation have been removed.

### 7.1 Long-term identity and strict first-connection verification (TOFU / pinning)

- **Independent Ed25519 keypair per node**: on first sync start a 32-byte seed and keypair are generated and atomically written to `data/sync/node_identity.key` (hex seed, owner-only permissions), staying stable across restarts. The long-term private key signs only; it never encrypts traffic or negotiates keys. A corrupted key file causes a startup error rather than silently rotating identity.
- **Heaviest checks at handshake time**: all expensive verification happens during the handshake — mutual **Ed25519 signatures** (private-key possession) plus **`Secret` (PSK) proofs** (two factors), timestamp freshness (`HandshakeClockSkewMs`), and a CSPRNG 32-byte nonce replay cache. The responder emits **no byte derived from `masterKey` or `Secret` before validating the initiator's PSK proof**: the `authProof` and signature in `Auth` cover only the PSK-free handshake transcript, so an attacker cannot run an offline dictionary attack against `Auth`; every guess must complete an online handshake and is subject to failure bans and token buckets. TOFU pins are **atomically persisted to disk only after signatures, PSK proof, and the encrypted confirmation round-trip all succeed**, so failed attempts can never poison the trust store.
- **Pinning vs. TOFU**:
  - **Explicit pinning (strongest)**: set `Nodes[i].PublicKey` to the peer's 64-char hex Ed25519 public key; only signatures from that key are ever accepted.
  - **Trust On First Use (TOFU, `TrustOnFirstUse: true`, default)**: for nodes without `PublicKey`, the first fully verified connection atomically saves `nodeId → Ed25519 public key` into `data/sync/trusted_nodes.json` (first-writer-wins with conflict rejection under a mutex) and logs the pinned fingerprint. Every reconnect must match the pinned key — even if `Secret` later leaks, an attacker without the original node's Ed25519 private key cannot connect. A corrupted trust-store file aborts sync startup instead of silently re-learning keys.
  - **Strict allowlist (`TrustOnFirstUse: false`)**: never learn new keys automatically; accept only keys configured in `PublicKey` or already present in `trusted_nodes.json`.
  - **Cross-branch key announcement**: non-adjacent nodes in the static spine tree never handshake directly, so each node broadcasts a self-signed `IdentityAnnounce` (`nodeId`, public key and an Ed25519 signature over that binding) at startup and whenever a connection becomes ready. Receivers verify the signature, check it against `Nodes[].PublicKey` and any existing pin before pinning, and re-flood announcements learned over unicast. Configured keys always win; conflicting announcements are rejected and counted in `verifyFailures`, so a relay cannot substitute another node's key.

### 7.2 Handshake flow and perfect forward secrecy (PFS)

Every connection generates a fresh ephemeral **X25519 ECDHE** keypair and wipes the ephemeral private key with `sodium_memzero` immediately after use:

1. `I → R` `Hello` (`version = 3`): `nodeId`, timestamp, random `nonceI`, long-term Ed25519 public key, ephemeral X25519 public key. Legacy handshake versions are rejected (anti-downgrade).
2. Responder verifies node allowlist, timestamp window, nonce uniqueness, and key-pin precheck, then generates `nonceR` and its ephemeral X25519 pair, computes `dh = X25519(ephSkR, ephPkI)` (libsodium rejects low-order points and all-zero secrets), and derives `masterKey` via **HKDF-SHA256** over `dh || H(Secret)` with salt `nonceI || nonceR` and info bound to the full transcript (version, both nodeIds, timestamps, nonces, long-term keys, ephemeral keys). It replies `Auth` containing its public parameters, an `authProof` hashing only the PSK-free transcript, and `sigR` (Ed25519 signature over that same transcript) — **`Auth` contains nothing derived from `masterKey` or `Secret`**, so it cannot serve as an offline dictionary oracle.
3. Initiator verifies `authProof` (constant-time comparison), `sigR`, and the pinned key for `R`. It then replies `Ready` carrying `pskProofI = keyedHash(masterKey, "LOI-SYNC-PSK-PROOF-I-V3")` and `sigI` bound to `masterKey`.
4. Responder verifies `pskProofI` and `sigI`, atomically commits any new TOFU pin, derives the session keys, and replies with an encrypted `Ready("ok")` frame on the session channel. The initiator marks the connection usable only after decrypting that frame successfully (which also proves `R` holds the matching `Secret`).

**Forward secrecy**: session keys derive exclusively from fresh ephemeral ECDH and the PSK; long-term Ed25519 keys only sign. Even if long-term private keys or `Secret` are compromised later, previously recorded traffic cannot be decrypted. The protocol `version` and all identity parameters are hashed into the transcript to prevent downgrade and parameter-tampering attacks.

### 7.3 High-performance data plane and automatic rekeying

- **AEAD primitive**: **XChaCha20-Poly1305-IETF** (`crypto_aead_xchacha20poly1305_ietf_*`, 256-bit key, 192-bit nonce) encrypts and authenticates in a single pass. Throughput reaches GB/s on SIMD x86_64, and asymmetric operations (sub-millisecond) run only once per connection setup.
- **Frame layout**: `[u32 epoch][u64 seq][ciphertext][16B Poly1305 tag]` with plaintext `[u32 type][payload]` — the **message type is encrypted inside the ciphertext** as well — and AAD binding `[epoch][seq]`. Fixed overhead is only 28 bytes (down from 44).
- **Nonce**: `16-byte derived prefix || 8-byte monotonically increasing seq`, never reused under the same key.
- **Automatic rekey (forward ratchet)**: after **65,536 frames** or **256 MiB** per direction, the sender derives the next key and nonce prefix from the current key and wipes the old key. The receiver transitions on the TCP-ordered stream and commits the new epoch key **only after AEAD verification succeeds**, so forged epoch fields cannot desynchronize state.
- **Direction separation**: initiator-to-responder (`i2r`) and responder-to-initiator (`r2i`) keys are derived independently via HKDF.

### 7.4 Ingress DoS hardening and data-plane controls

- **Handshake ingress protection**: handshake frames are capped at **64 KiB** (actual handshakes are a few hundred bytes); receive buffers grow in chunks proportional to **bytes actually received** rather than pre-allocating declared lengths; per-frame reads stall out after `min(HandshakeTimeoutMs, 800)` ms, so Slowloris drip-feeds cannot keep a handshake alive; concurrent handshakes are capped globally (`MaxConcurrentHandshakes`) and to 2 per source IP (`kMaxHandshakesPerIp`), with per-source IP token-bucket rate limiting (burst 16, 8/s) plus temporary bans (60s after 5 failed handshakes) and bounded state-map cleanup. Banned IPs are not locked out outright: they enter a probation channel (one token every 2 seconds) and are unbanned immediately once a handshake with valid credentials succeeds, so legitimate nodes behind a shared NAT are not collateral damage.
- **Thread and exception safety**: handshake workers are registered in a reaped queue (completion flag plus periodic `join` in the accept loop); `stop()` first waits for the active count to reach zero, then reaps and joins every worker before tearing down state, so no thread outlives the objects it touches. Worker entry points and the connection read loop catch all exceptions so malformed inputs or resource errors cannot trigger `std::terminate`. Frame decoding validates row, cell and vector counts against the remaining byte budget, so forged count prefixes cannot cause oversized preallocation.
- **Data-plane controls**: frames require strictly contiguous `seq` and valid AEAD tags. Remote change origins must be in `Nodes` and self-origin loops from our own `nodeId` are rejected; change batches whose HLC wall clock deviates from local time by more than `MaxHlcSkewMs` are rejected to prevent clock-poisoning lockups. Server-side `SnapshotRequest` handling is throttled to at most one snapshot per dataset per 2 seconds per connection. Restricting source IPs to cluster peers via firewall/security groups is still strongly recommended.
- **Long-lived connection lifecycle**: frames are read in real 16 KiB chunks with a 1.5-second stall timeout per chunk (`kFrameStallMs`), so a peer that declares a huge frame without sending the body is disconnected without any pre-allocation; writes stall out after 5 seconds, and connections that deliver no frame for 60 seconds are reaped; warnings are throttled to one per key per 5 seconds so attack traffic cannot flood the log disk.

### 7.5 Control-plane identity binding

- Direct unicast messages (`msgId == 0`) must have `sourceNode` equal to the authenticated connection identity `conn->nodeId`; `PreVoteRequest` / `PreVoteResponse` / `VoteRequest` / `VoteResponse` must carry `nodeId` equal to `sourceNode` with the candidate/voter distinct from the local node, and `Heartbeat` must have both `nodeId` and `leaderId` equal to `sourceNode`, all inside the `Nodes` whitelist; multi-hop forwarded messages keep the original `sourceNode` along the tree path and rely on quorum vote proofs plus the trusted-node boundary.
- `TreeUpdate` is accepted only from the leader itself (`leaderId == nodeId == sourceNode`), and every edge must stay inside the `Nodes` whitelist, be loop-free, duplicate-free, and trace back to the leader; invalid trees never rewrite the local parent or children.
- **Persisted election state and corruption blocking**: `term` and `votedFor` are atomically persisted to `election_state` in the runtime data directory; term increases and vote grants are persisted before updating memory or replying. A corrupt file logs an error and blocks starting elections, granting pre-votes/votes, and accepting higher terms instead of silently resetting to 0 and breaking Raft election safety.
- **Pre-vote boundary**: `PreVoteRequest` uses prospective term `term + 1`, and voters do not change their term/vote state or write to disk; they sign approval only when not `Leader`, without a valid leader heartbeat within `ElectionTimeoutMinMs`, with a higher prospective term and a candidate log key not behind their own. Long-partitioned or restarted lagging nodes therefore cannot inflate cluster terms or disrupt a healthy leader by repeatedly pre-voting; a real election starts only after a pre-vote majority.
- **Log-freshness comparison**: `PreVoteRequest` / `VoteRequest` carry `{latest observed HLC, max applied/local seq}` plus the applied vector; with multi-origin data, a candidate is up to date when that total-order key is not less than the local key, avoiding per-origin dominance deadlocks under local writes.
- `LeaseRequest` must carry `origin` equal to the connection identity; every origin-based decision in snapshot and delta handling only recognises nodes inside the `Nodes` whitelist.
- **Election proofs**: every `VoteRequest` carries the candidate's self-vote signature over `(term, candidate = self)`; affirmative `PreVoteResponse` and `VoteResponse` messages carry Ed25519 signatures over `(prospective term, candidate)` and `(term, candidate)` respectively; after collecting a quorum a candidate attaches those `VoteProof` entries to `Heartbeat`. Receivers verify that signers are whitelisted `Nodes`, have configured or pinned public keys, and that signatures bind the current term and candidate/leader identity before requiring the deduplicated count to reach quorum; otherwise the message is dropped with a throttled warning. A node holding only one valid identity can no longer skip voting to proclaim itself leader or forge valid heartbeats/votes.
- **Lease and step-down**: the `Leader` refreshes `lastQuorumAt` only when deduplicated heartbeat ack nodes plus itself reach quorum; beyond `Election.LeaseTtlMs` without quorum confirmation it steps down and logs `stepped down ... (quorum lost)`. `Ready` only validates identity and no longer carries or mutates term/leader; `VoteResponse` is processed only by a `Candidate`, `Leader` ignores unsolicited `VoteResponse` frames even with a higher term, and `Heartbeat` requires valid quorum vote proofs, persists a higher term, steps down to `Follower`, and adopts the new leader.

## 8. Operations and Troubleshooting

Each dataset with sync enabled creates six internal sync tables (no manual maintenance required):

| Table | Contents |
| --- | --- |
| `_sync_journal` | Locally produced logical change journal (`origin, seq, hlc, payload`) |
| `_sync_cells` | Cell-level LWW versions and tombstones (`table, key, col, wall, logic, node`) |
| `_sync_applied` | Largest contiguous sequence applied from each origin |
| `_sync_schema` | Table schema fingerprints and column descriptors |
| `_sync_state` | Dataset-level sync state (HLC, baseline marker, etc.) |
| `_sync_compaction` | Compaction watermark floor per origin (`tbl, origin, seq, wall, logic`); journal entries with `seq <= floor.seq` have been trimmed |

JSON datasets do not add these tables to business databases; they live in `data/sync/json_sync.db`: `js_cells` (slot LWW versions and tombstones), `js_journal` (change journal), `js_applied` (per-origin watermarks), and `js_state` (HLC, baseline flags, and `floor:<origin>` compaction watermarks).

Key log lines:

- `DatabaseSync node <id> became leader at term <term>`: this node became leader;
- `DatabaseSync node <id> stepped down at term <term> (quorum lost)`: the leader did not confirm a heartbeat-ack majority within its lease and stepped down;
- `DatabaseSync election state file is corrupt`: the election state file is corrupt and the node refuses to start elections or grant votes until `election_state` is repaired/cleared;
- `DatabaseSync connected to node <id>`: a secure connection to a node was established;
- `DatabaseSync sending snapshot for dataset '<name>' to node <id>`: the journal gap was too large, so the node falls back to a snapshot;
- `DatabaseSync has an even number of voters (...)`: even voter count; switch to an odd number when possible;
- `DatabaseSync dataset '<name>' is excluded from synchronization`: an unsupported dataset was configured.

Common issues:

| Symptom | What to check |
| --- | --- |
| Nodes never connect | Check `Nodes` addresses/ports, TCP reachability, matching `Secret` values, and duplicate `NodeId` values |
| Configuration error and sync does not start | `validate()` requires `Secret` of at least 32 bytes, `Nodes` containing this node, non-zero ports, and a minimum election timeout no greater than the maximum |
| A table never converges | Make sure the table has been opened and registered via `TypedTable::open`; check that both sides use the same table version and type name |
| No leader for a long time after the leader dies | Check whether surviving nodes still form a majority; inconsistent membership causes split votes |
| Snapshots keep triggering | A node has been offline for a long time or catches up too slowly, so required journal entries were trimmed; this is expected self-healing behavior |
| `json:*` data does not sync | Ensure every node explicitly lists the matching `json:cdk` / `json:notice` / `json:script` / `json:playerdata` in `Datasets` (absent by default) and `DatabaseSync.Enabled` is `true` |
| Remote `playerdata` not written to disk | This node has no `xuid → uuid` mapping for that player yet. Data is staged safely in `json_sync.db` and merges into `player-<uuid>` when the player joins and `claimPlayer` runs |

## 9. Tests

`tests/common/data/sync/SyncStorageTest.cpp` covers the core sync paths:

- `SyncCryptoTest`: standard vectors for SHA-256, HMAC-SHA256, and ChaCha20;
- `SyncProtocolTest`: `ChangeSet` / `SyncMessage` encode-decode round trips, `SecureSession` rejection of tampered frames and replays;
- `SyncStorageTest`: outer transaction merging nested savepoints and discarding on rollback, convergence between two databases and player claiming, absolute-value capture and application for TimeFold, compaction floors and advancing journal extents, paginated snapshots matching whole results, version-table GC and stale-write guards, bulk version preload on regular and TimeFold tables, `LocalOnly` capture filtering and remote rejection, `SingleWriter` owner checks/rejection counting, `KeyOwner` per-row owner checks, remote rejection and local write rollback, and `explainRow` versions and tombstones, metrics and `diagnostics()` text, configuration validation for diagnostics and policy fields, two-node/two-dataset bidirectional journal convergence, and clean reclamation of scheduler threads after `SyncRuntime::start()`/`stop()`.

`tests/common/data/sync/SyncSecurityTest.cpp` covers protocol v2 security paths (handshake v3): RFC 5869 HKDF-SHA256 official vector, Ed25519 identity persistence and tamper rejection, X25519 ECDH binding with PSK and signatures (`authProof` and the responder signature payload free of `masterKey`, initiator `pskProof` bound to `masterKey`, legacy handshake versions rejected), XChaCha20-Poly1305 `SecureSession` hiding message types inside ciphertext, epoch/ciphertext tamper rejection without corrupting receiver state, continuous traffic across key rekeys, TOFU first-use pinning surviving restarts with impersonation rejected, and ChangeSet signature dataset binding with tamper detection for cells, sequence numbers and row-level versions.

`tests/common/data/sync/JsonSyncTest.cpp` covers JSON sync paths: local diff and journal trimming, CDK `player` / `player_xuid` concurrent union and idempotent replay, skipping invalid rows without blocking `seq`, journal convergence matching snapshots with monotonic watermarks, snapshots filtered by `origin` with row versions emitted, paginated snapshots matching whole results, and `playerdata` stashing, claiming, and fallback-key migration.

`tests/common/data/sync/SyncConfigTest.cpp`, `SyncDiagnosticsTest.cpp`, and `SyncRateLimiterTest.cpp` cover operational configuration and diagnostics: `Diagnostics.Format` enumeration checks, `Repair.MaxInboundSnapshotBytesPerSecond` range checks, existing handshake/transport/thread/snapshot/policy limits, text and JSON diagnostics field consistency, JSON escaping of dataset names, omission of empty vectors, and token-bucket burst consumption, time-based refill, one-second capacity cap, oversized-page admission, and clock regression handling.

Build the server target in debug mode as described in the [Testing Guide](./testing.md); the tests run automatically when the server starts:

```bash
xmake f -m debug --target_type=server -y
xmake -y
```
