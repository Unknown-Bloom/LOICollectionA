# Database Sync Across Servers

> [!NOTE]
> This article describes multi-server database synchronization (`DatabaseSync`) introduced in LOICollectionA 1.19.0. It supports both SQLite datasets backed by `BlockStore` and four JSON datasets backed by `JsonStorage` (`json:cdk`, `json:notice`, `json:script`, `json:playerdata`).

`DatabaseSync` turns the databases of several servers into a **decentralized-write, eventually consistent** cluster: every node reads and writes locally, the control plane elects a leader through a full Raft-style election (used for heartbeat aggregation, trim-advice coordination, and optional player Fence coordination), and the data plane floods batch-authenticated, pack-encrypted logical changes over a static spine tree. It combines four parts:

- **Control plane**: pre-vote, terms, randomized election timeouts, persisted `term`/`votedFor`, majority voting, heartbeat lease with quorum confirmation, and leader step-down (full Raft-style election);
- **Data plane**: a static B-ary spine tree ordered by `NodeId`, local journal sealed into Merkle batches carried in `Pack` frames flooded along tree edges, gaps filled via vectors and `RequestRange`;
- **Snapshots and repair**: per-origin signed `SnapshotManifest`, paged fetch and atomic install; periodic digest comparison detects same-watermark divergence; leader-aggregated watermarks drive journal trimming;
- **Storage layer**: hybrid logical clock + cell-level LWW + delete tombstones + optional player write fence (the minimal CRDT set).

## 1. Goals and Boundaries

| Goal | How it is achieved |
| --- | --- |
| Any node can write | Local transactions commit directly without waiting for election or network acknowledgement |
| Convergence after partitions | Each node keeps its own change journal; on reconnect, vector gaps are refilled with `FULL`/`PARTIAL` batches or per-origin snapshots are installed |
| Bounded at 30 nodes | Static B-ary spine tree bounds steady-state connections, batch authentication and pack encryption cut cryptographic overhead, fixed I/O and worker thread pools |
| Player handoff consistency (optional) | `PlayerFence` uses a leader-coordinated monotonic epoch; `Quorum` mode persists on a majority and waits for watermark catch-up before allowing player writes |
| No physical SQL replication | Only logical rows ("table + canonical row key + column values") are synced, then materialized locally into the block model and side tables |
| Consistent player identity across servers | Licensed `xuid` is the canonical identity; `uuid` is only a local mapping |
| Secure transport | libsodium suite: mutual Ed25519 signatures + ephemeral X25519 ECDHE (PFS) + HKDF-SHA256 (with PSK) + XChaCha20-Poly1305 AEAD, first-use key pinning (TOFU / pinning), anti-replay and automatic key rekeying |
| Low intrusion | Modules keep using `TypedTable` / `TimeFold`; the storage layer captures changes automatically |

Boundaries:

- The `behaviorevent` dataset does not participate in synchronization (event logs are large and strongly local); it is skipped with a warning if configured;
- JSON datasets use the `json:` prefix and must be listed explicitly in `Datasets` (they are not in the default list); unsupported `json:*` names are skipped with a warning;
- The member list is **static configuration**: every node lists all members (including itself) in `Nodes`; runtime membership changes are not supported;
- Synchronization is asynchronous and eventually consistent: local writes take effect immediately and other nodes converge after receiving changes; cross-server linearizable reads are not provided;
- **Full replication, no sharding**: every dataset is replicated in full across the cluster and all nodes share the same logical data. No per-player or per-row shard routing exists; player leases and pushes cover the whole dataset, avoiding invisible data when no read routing exists;
- **Snapshots are served by the origin itself**: the signed manifest can only be issued by the node owning the missing `origin`, and pages are fetched only from that node's connection; if an origin goes permanently offline, its historical cells cannot be recovered via another node's signed snapshot;
- **Single protocol stack**: the current protocol uses handshake v3 and the active message types (`PreVote` is 44/45, etc.); `TreeUpdate`, `LeaseRequest`, `LeaseGrant`, `Redirect`, and legacy `SnapshotRequest`/`SnapshotBegin`/`SnapshotChunk`/`SnapshotEnd` keep only enum/priority numbers for compatibility and no longer participate in data-plane flows;
- **Player Fence is disabled by default**: `BestEffort` only reduces handoff races, while `Quorum` provides majority sealing and catch-up semantics; see section 3.8 for details.

## 2. Architecture Overview

```txt
            Control plane (full Raft-style election)    Data plane (static spine tree + Pack flood)
   +------------------------------------------+  +--------------------------------------+
   |  PreVote / term / persisted votedFor     |  |  static B-ary tree (root = min NodeId)|
   |  majority votes / quorum ack lease       |  |    |- child A -- grandchild A1        |
   |  heartbeat aggregation / trim / Fence    |  |    \- child B                         |
   +------------------------------------------+  +--------------------------------------+
          leader and data-tree root are independent   local write -> capture journal -> Merkle batch -> Pack flood
```

### 2.1 Control Plane: Full Raft-Style Election

- Each node is explicitly in one of `Follower`, `PreCandidate`, `Candidate`, or `Leader`; election timeouts are randomized between `ElectionTimeoutMinMs` and `ElectionTimeoutMaxMs`.
- **Persistent state**: `term` and `votedFor` are atomically persisted to `election_state` in the runtime data directory (via `SyncCrypto::writeFileAtomic`) before every change; a restarted node restores this state before participating. A missing file means a fresh state; a corrupt file is logged as an error and blocks starting elections, granting pre-votes/votes, and accepting higher terms instead of silently resetting to 0.
- **Pre-vote**: when a `Follower`, `Candidate`, or `PreCandidate` times out, it enters `PreCandidate` and sends `PreVoteRequest` for `term + 1` carrying its log-freshness key `{latest observed HLC, max applied/local seq}` and applied vector, without changing `term`/`votedFor` or writing to disk. A voter grants only when it is not `Leader`, has not seen a valid leader heartbeat within `ElectionTimeoutMinMs`, the prospective term is greater than its current term, and the candidate log key is not behind its own; `PreVoteResponse` carries an Ed25519 signature over `(prospective term, candidate)`. Pre-votes are not remembered per voter. After a pre-vote majority the candidate starts a real election at that prospective term (a single-node cluster starts the real election and wins directly).
- **Real vote**: a `Candidate` persists `{term, votedFor = self}` and sends `VoteRequest` with its self-vote proof, log key, and applied vector; voters validate identity, `nodeId == sourceNode`, the candidate self-vote proof, and log freshness, persist a higher term before stepping down to `Follower`, and vote at most once per term for a candidate (persisting `{term, candidate}` and resetting the election deadline before granting). Affirmative `VoteResponse` messages carry an Ed25519 signature over `(term, candidate)`; only a `Candidate` counts valid same-term votes, and upon quorum it becomes `Leader` and attaches all `VoteProof` entries to heartbeats.
- **Heartbeats and lease**: the `Leader` periodically broadcasts `Heartbeat` carrying quorum vote proofs; receivers verify leader identity and proofs, persist and step down on a higher term before adopting the new leader, while a same-term `Leader` ignores foreign heartbeats. The `Leader` refreshes `lastQuorumAt` when deduplicated heartbeat ack nodes plus itself reach quorum; if more than `Election.LeaseTtlMs` passes without quorum confirmation, it logs `stepped down ... (quorum lost)` and becomes `Follower`. `isLeader()`, `leaderKnown()`, `leaderId()`, and Fence handling check lease expiry immediately.
- After a connection is established, both sides exchange `Ready`, table schemas, and applied vectors. `Ready` only validates identity and no longer rewrites term or leader information; leader discovery happens through proof-carrying `Heartbeat` messages. Control requests that need leader coordination (such as player Fence) are routed to the locally known leader; `Redirect`, `TreeUpdate`, `LeaseRequest`, and `LeaseGrant` keep only enum numbers for legacy frame-priority compatibility.
- An odd number of voting nodes is recommended so partitions can still form a majority; the runtime logs a warning when the voter count is even.

### 2.2 Data Plane: Static Spine Tree and Batch Flooding

The data plane does not rely on the leader or on a leader-pushed `TreeUpdate`: members are sorted by `NodeId` and arranged into a fixed B-ary spine tree (`Spine.Fanout`, default 5; 30 nodes have height 2; `ids[0]` is the topology root independent of the leader). For `i > 0`, `parent(i) = ids[(i - 1) / fanout]`, and each node keeps steady-state links only to its primary parent and direct children (the root connects only to children). Each non-root node builds an ordered backup-parent candidate list (siblings under the same parent, nodes of adjacent parent groups at the same depth, then ancestors); when the primary parent is unreachable it dials backup candidates with a staggered schedule by `NodeId`, establishes a temporary parent edge via `SpineAttach`/`SpineAck`, and prunes redundant backup links once the primary parent recovers.

- **Connections and routing**: steady-state degree is `1 parent + <=Fanout children` (`<=6` by default), with at most one extra temporary parent link during failover; routed unicasts (vote responses, `RequestRange`, snapshot page requests, `SpineAttach`, Fence coordination) compute the next hop on the static tree — downward to the matching child when the target lies in the local subtree, otherwise upward through the parent or current temporary parent; flooding traverses all tree edges (including temporary ones), never echoes to the ingress neighbour, and deduplicates by `(source, msgId)` with TTL `Spine.MaxHops` (default 12) and LRU capacity `Spine.FloodDedupEntries` (default 4096).
- **Batch authentication (`OriginBatch`)**: local `ChangeSet`s are first journaled in `_sync_journal` with the business transaction; a worker reads contiguous `seq` entries in `Transport.BatchWindowMs` (default 2ms) or when full, and seals batches capped by `Transport.MaxBatchLeaves` (default 128, hard cap 128) and `Transport.BatchBytes` (default 256 KiB). Leaf encoding zeroes the single-`ChangeSet` signature and uses a domain-separated BLAKE2b Merkle tree (`LOI-SYNC-BATCH-LEAF-V2` for leaves, `LOI-SYNC-BATCH-NODE-V2` for internal nodes, odd last leaf promoted); the header carries `dataset/origin/firstSeq/lastSeq/leafCount/payloadBytes/root` and is signed with the origin identity via Ed25519 (domain `LOI-SYNC-BATCH-HEADER-V2`). `seq` ranges must be contiguous; discontinuous changes are split into separate batches.
- **Pack encryption**: multiple `BatchEnvelope`s are merged into one `Pack` (at most `kMaxPackEnvelopes = 32` envelopes, total plaintext <= `Transport.PackBytes` default 1 MiB and <= `MaxFrameBytes - 256`), ordered deterministically by `(dataset, origin, firstSeq)`. The whole pack is sealed once as a single `MessageType::Pack` encrypted frame using XChaCha20-Poly1305 while each envelope keeps its own header signature and Merkle root.
- **Flood forwarding and dedup**: on receiving a `Pack`, a node first checks a short-lived batch cache key `(dataset, origin, firstSeq, lastSeq, first 16 bytes of root)` (up to 1024 entries), then verifies the origin signature, Merkle root or partial leaf proofs, row structure, and HLC window. Verified envelopes are re-packed untouched and forwarded to every neighbour except the ingress node (relays never re-sign or rewrite payloads); they then enter per-dataset application. Envelopes whose origin key is not yet known are deferred (up to 64, wait up to 10 seconds for `IdentityAnnounce` pinning, then retry or drop with a warning).
- **Gap repair**: neighbours periodically (about 1-second throttle) exchange `Vectors` carrying per-`(dataset, origin)` applied sequence and journal extents (`minSeq/maxSeq/floorSeq`). For a gap not yet trimmed, `RequestRange` is sent: the owning origin reads its journal and builds `FULL` envelopes; other nodes first try the in-memory batch cache (up to 64 per `(dataset, origin)`, 512 total) and build `FULL`/`PARTIAL` envelopes from cached headers and leaf hashes (`PARTIAL` leaves include Merkle inclusion proofs). If the needed range is below the peer's floor or otherwise unavailable, the node falls back to the `SnapshotManifest` flow in section 3.4.
- **Control and snapshot frames**: election, heartbeat, Fence, and digest messages use the control queue; `Pack` uses the data priority; snapshot manifest/page frames use the snapshot queue with throttled paging (see section 3.4).

### 2.3 Conflicts and Convergence

- Each dataset maintains an independent change journal, where `(origin, seq)` uniquely identifies a `ChangeSet`; `seq` increases strictly per origin.
- Verified envelopes from a `Pack` are forwarded first, then fed into `pending` per `(dataset, origin)`; only contiguous `seq == applied + 1` ranges are applied in a single SQLite transaction covering business rows, journal, and `applied`, so no partial application state is visible. Duplicate or stale `seq` values are ignored idempotently; out-of-order entries stay in `pending` (up to 512 per origin, dropping the largest `seq` when exceeded) while the missing range is requested from the peer.
- Connections exchange `SchemaList` on establishment; if a table fingerprint differs from the local schema, that dataset is marked in `blockedDatasets` on that connection and subsequent vectors, batches, snapshot pages, and digests are skipped while logging `DatabaseSync schema mismatch ... dataset rejected`, preventing mis-materialization under schema drift.
- A single `Pack` may carry envelopes for multiple datasets and origins; accepted envelopes are grouped by dataset and enter independent serialized apply stripes.

### 2.4 Internal Modules, Locking and asio Event-Driven Runtime

`SyncService.cpp` keeps only the `SyncService` facade, the `Impl` composition root and `start`/`stop`. Internals live under `src/LOICollectionA/data/sync/internal/`:

| File | Responsibility |
| --- | --- |
| `SyncService.cpp` | Facade, composition root, identity/trust store loading and lifecycle |
| `SyncCore.{h,cpp}` | Runtime context, config, `SpineTopology`, `FloodDedup`, worker pool and I/O threads |
| `SyncTopology.{h,cpp}` | Static B-ary spine tree: parent/children/neighbours/backup/next hop/max hops |
| `SyncFrame.{h,cpp}` | Frame helpers, `Connection` (three-priority send queues, secure session, read/write timers with cancel mutex) |
| `SyncLink.{h,cpp}` | Accept/connect callbacks, handshake, connection table, flood/routed/reply sends, send queues and read deadlines |
| `SyncControl.{h,cpp}` | Full Raft-style election (pre-vote, persisted `term`/`votedFor`, log-freshness comparison, heartbeat lease with quorum confirmation, leader step-down), heartbeat watermark aggregation, trim advice, player Fence prepare/promise/grant coordination and `fences.txt` persistence |
| `SyncData.{h,cpp}` | `Pack` verification and flood forwarding, ordered per-`(dataset, origin)` batch apply, Merkle batch cache, deferred packs waiting for keys, vectors/gap repair, snapshot materialization/paging/install, digest repair, journal trimming |
| `SyncBatch.{h,cpp}` | `BatchHeader`/`BatchEnvelope`/`Pack` codecs, Merkle root/proofs, header signing/verification, digest leaf hashes |
| `SyncJournal.{h,cpp}` | SQLite `_sync_*` schema, journal/applied/compaction/schema reads and writes, bulk version preload, trim and GC |
| `SyncCapture.{h,cpp}` | Logical change capture on commit, row merging, xuid canonical keys and player Fence local-write authorization |
| `SyncExecutor.{h,cpp}`, `SyncTransport.{h,cpp}`, `SyncAsioExecutor` / `SyncAsioTransport` | Injectable executor/transport interfaces and production asio implementations (I/O threads, worker pool, accept/dial and timers) |

**Concurrency model**: `SyncService` receives its executor and transport through `SyncNodeDeps`; default `defaultSyncNodeDeps()` uses asio. `AsioExecutor` runs `Transport.IoThreads` (default 2) I/O threads on an `io_context` and `Transport.WorkerThreads` (default 4) worker threads on an `asio::thread_pool`; `AsioTransport` runs one additional internal `io_context` thread for accept/dial callbacks. `SyncLink` read/write loops are posted via `postIo` and poll the non-blocking `ISyncSocket` with `readSome`/`writeSome`, yielding through a 10ms timer on would-block; handshake, verification, batch application, snapshot materialization/install, digests, and trimming run on workers or under dataset serialization. Control messages are dispatched on I/O threads to `SyncControl` (guarded by `mControlMutex`); `Pack` and snapshot pages are offloaded to workers. Each dataset hashes to one of 16 serialized apply stripes (`SyncData::stripeFor`), so a dataset commits one batch transaction at a time.

**Queue and lock constraints**: send queues are guarded by `Connection::queueMutex` and split into control/data/snapshot priorities — control has a fixed 256 KiB cap outside the total limit, while data and snapshot share `Transport.QueueBytes` (default 4 MiB); `dequeueSealed` seals frames under `Connection::sendMutex`. Read/write deadline timers are guarded by `Connection::timerMutex`, and `AsioTimer` uses its own mutex around cancel/callback to avoid cross-thread cancellation races; writes are monitored against `Transport.WriteStallMs`, reads use the absolute `Transport.FrameDeadlineMs`. Dataset locks are never held while taking connection locks or sending network messages; sends and dirty marks happen after releasing dataset locks.

### 2.5 Protocol and Message Type Overview

- **Handshake (plaintext frames)**: `Hello` (`version = 3`, node identity/timestamp/nonce/long-term Ed25519 key/ephemeral X25519 key) -> `Auth` (responder identity/`authProof`/`sigR`) -> `Ready` (initiator PSK proof and `sigI`) -> encrypted `Ready("ok")` confirmation. Handshake frames are hard-capped at 64 KiB; plaintext body layout is `[u32 type][u32 payloadLen][payload]`.
- **Encrypted frame**: `[u32 length][u32 epoch][u64 seq][ciphertext + 16B tag]` with plaintext `[u32 MessageType][payload]`; AAD binds epoch/seq, and the message type is hidden from the transport. `MessageType` groups:
  - Control/election: `VoteRequest=10`, `VoteResponse=11`, `Heartbeat=12`, `HeartbeatAck=13`, `PreVoteRequest=44`, `PreVoteResponse=45`; `Ready=3` and `IdentityAnnounce=43` handle connection setup and key announcement.
  - Data plane: `Vectors=20`, `ChangeBatch=21`, `RequestRange=22`, `Ack=26`, `SchemaList=27`, `Pack=31`, `DigestSummary=37`.
  - Snapshots: `SnapshotManifestRequest=42`, `SnapshotManifest=39`, `SnapshotPageRequest=40`, `SnapshotPage=41`.
  - Topology and Fence: `SpineAttach=32`, `SpineAck=33`, `FencePrepare=34`, `FencePromise=35`, `FenceGrant=36`.
  - Retained/compatibility: `SnapshotRequest=19`, `SnapshotBegin=23`, `SnapshotChunk=24`, `SnapshotEnd=25`, `TreeUpdate=14`, `LeaseRequest=15`, `LeaseGrant=16`, `Redirect=17`, `DigestMismatch=38`, `Ping=29`, `Pong=30`, `Error=28`, etc., keeping only their numbers or error-reporting role.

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
- Conflict granularity is the **cell**: `_sync_cells(table, key, col)` stores the version `CellVersion{fence, wall, logic, node}` of the latest write. When player Fence is enabled, `fence` is compared first, then `wall -> logic -> node`; the greater one wins. Without Fence or on non-player rows, `fence = 0`.
- Deletes are recorded as tombstones with `col = -1`; a row reappears if a later cell update carries a version greater than the tombstone. `Clear` is handled with a per-table clear version.
- Because comparison is per cell, two servers updating different columns of the same row merge instead of overwriting each other as a whole row.
- Local capture still generates one Ed25519 signature per `ChangeSet` inside the business transaction for journal replay and legacy `ChangeBatch` compatibility; when sealing an `OriginBatch`, leaf signatures are zeroed and authentication is provided by the batch header signature plus Merkle root to avoid duplicate signing overhead.

### 3.3 Ordering, Idempotency and Deduplication

- `_sync_journal(origin, seq, hlc_wall, hlc_logic, payload)` stores the encoded `ChangeSet`, serving as resend/snapshot-proof data and as the basis for a new node to catch up; `_sync_applied` records the largest contiguous applied sequence per origin.
- Application is strictly serialized per `(dataset, origin)`: `ingestChangeSets` idempotently drops `seq <= applied`; contiguous `seq == applied + 1` entries form a batch applied in one SQLite transaction through `applyBatchMany` (business tables, `_sync_cells`, journal, and `applied`); out-of-order entries stay in `pending` (limit `kMaxPendingPerOrigin = 512` per origin, dropping the largest `seq` beyond that), and a missing `applied + 1` triggers `RequestRange` along the ingress connection (or via tree routing).
- `Pack` forwarding happens after signature/content verification but before disk application, reducing relay latency and keeping relays from blocking on apply; downstream nodes rely on `seq` continuity and idempotent `applied` to tolerate reordering, duplication, and multi-path delivery.
- **Bulk version preload on apply**: `applyBatchMany` groups row keys by table, preloads versions through `SyncJournal::readCellVersionsBatch` (fixed 500-placeholder `IN` queries in chunks), evaluates LWW and stale-write guards in memory, then writes `_sync_cells` cell by cell; repeated keys and TimeFold rows in the same batch share the updated in-memory version map.
- **Signature and digest boundaries**: `batchLeafHash` hashes canonical leaf payloads with a domain-separated BLAKE2b label, and `batchMerkleRoot` builds the tree. The Ed25519 header signature covers `dataset/origin/firstSeq/lastSeq/leafCount/payloadBytes/root`. `verifyBatchEnvelope` checks leaf count, contiguous sequence range, payload budget, header signature, and full root or partial proofs; any failure drops the whole envelope and increments `verifyFailures`. Legacy direct `ChangeBatch` frames still verify per-`ChangeSet` signatures.

### 3.4 Snapshot Install, Digest Repair and Journal Trimming

#### 3.4.1 Snapshot trigger and paged protocol

- **Trigger**: after exchanging `Vectors`, `requestMissing` sends `SnapshotManifestRequest(dataset, origin)` to the origin when `floorSeq > 0 && local applied < floorSeq`, or when `local applied + 1 < minSeq` (the needed journal range has been trimmed); digest mismatches that cannot be repaired incrementally also request a manifest. The `origin` must be the target node's own ID, since only the origin serves its snapshot.
- **Materialization and manifest**: the provider calls `ISyncSource::snapshotPage(dataset, self, afterKey, 128)` to export live rows and tombstones belonging to itself through an opaque `(table, key)` keyset cursor (SQLite and JSON behave identically), grouping pages by `Repair.SnapshotPageBytes` (minimum 4096). Each page is encoded as `ChangeSet{origin=self, seq=0, hlc={}}` (rows only), and its hash is `batchLeafHash(encoded)`. Page count is capped at 16384 and total bytes by `Repair.SnapshotStageBytes` (default 64 MiB). `generation` increments per materialization on the node; `watermarkSeq` is the provider's local `applied[self]`; `root = batchMerkleRoot(page hashes)`; `SnapshotManifest` is signed with the provider identity (domain `LOI-SYNC-SNAPSHOT-V2` covering dataset/origin/generation/watermarkSeq/pageCount/totalBytes/root). Page payloads stay in the provider's in-memory `mSnapshotOut[dataset]` for page requests; a new request replaces that dataset's previous generation.
- **Receiver validation**: only accepts a manifest with `sourceNode == manifest.origin`, verifies dataset allowance and schema blocking, Ed25519 signature against the configured/pinned origin key, `pageCount <= 16384`, `totalBytes <= SnapshotStageBytes`, and local `applied[origin] <= watermarkSeq` (stale manifests ignored); active inbound snapshots must stay below `Repair.MaxInboundSnapshots` (default 2, empty snapshots excluded). Duplicate manifests with the same generation/root are ignored; a different generation replaces the staged session.
- **Page fetch and resume**: the receiver stages verified pages in memory (`mSnapshotIn`), with at most 2 pages in flight per origin and unacknowledged pages retried after 5 seconds; sessions with no progress for `Repair.SnapshotResumeWindowMs` (default 600000ms) are discarded with a warning. Page requests charge bytes estimated as `totalBytes / pageCount` against the `Repair.MaxInboundSnapshotBytesPerSecond` token bucket (0 unlimited); deferrals increment `repairThrottled` and retry on a later tick. A `SnapshotPage` response carries generation, page index, one page `ChangeSet`, and page hash; the receiver checks page hash, generation, index, source and `origin` equal to `manifest.origin`, and total staged bytes against `SnapshotStageBytes`.
- **Empty snapshot**: a manifest with `pageCount == 0` requests no pages and is installed directly with an empty row set on the next tick when `Repair.InstallSnapshot` is enabled, advancing the watermark when the origin has no remaining cells (for example after trimming).
- **Install**: after all pages arrive, page hashes are recomputed into a Merkle root and compared with `manifest.root`; a mismatch increments `verifyFailures`, logs a warning, and drops the session. On match, rows are decoded in page order and passed to `ISyncSource::installSnapshot(dataset, origin, rows, watermarkSeq)`. Inside one transaction the source:
  1. re-checks local `applied[origin] <= watermarkSeq`;
  2. deletes all cells owned by `origin` (`DELETE FROM _sync_cells WHERE node=?` in SQLite; `js_cells WHERE ds=? AND node=?` in JSON), clearing stale rows left after tombstone GC;
  3. applies snapshot rows as origin `origin` at `watermarkSeq` under cell-level LWW (with Fence precedence when enabled), accepting only versions that beat remaining cells from other origins;
  4. re-materializes affected `(table, key)` rows: deletes business rows when no cells remain (SQLite also removes blocks/props and TimeFold rows; JSON re-projects affected tables), otherwise rebuilds from remaining cells;
  5. advances `applied[origin]` to `watermarkSeq` and clears `pending` entries for that origin with `seq <= watermarkSeq`.
  Success records `snapshotRowsReceived`, logs `DatabaseSync installed snapshot for dataset '<name>' from origin <id>`, and marks the dataset dirty. With `Repair.InstallSnapshot = false`, the install step is skipped after validation.
- **Security and limits**: manifests can only be signed by the origin identity and pages are fetched only from the origin connection; page hashes and Merkle root ensure the transferred content matches the signed manifest, so tampered or truncated pages never install. There is currently no cross-node cached or re-signed snapshot path; if an origin stays permanently offline, its historical cells require origin recovery or offline rebuild.

#### 3.4.2 Digest repair (anti-entropy)

- Periodically (`Repair.DigestIntervalSeconds`, default 300s, 0 disables) each dataset computes `OriginDigest{origin, seq, count, root}` for every applied origin: cell leaves `(table, key, col, fence, wall, logic, node)` are hashed with domain tag `LOI-SYNC-CELL-V2` and combined into a Merkle root; `seq` is the current applied watermark.
- Digests are sent to all connected neighbours via `DigestSummary`. Receivers compare per origin: matching count and root are skipped; otherwise they increment `digestMismatches` and log a throttled warning. When local `applied < remote.seq`, they send `RequestRange` to `remote.origin`; otherwise (same or higher local watermark but different content), they request `SnapshotManifest` from `remote.origin` to recalibrate that origin.
- Digests only detect same-watermark divergence and do not replace `Vectors`, `RequestRange`, or snapshot installation; computation runs on periodic worker tasks reading local version sets.

#### 3.4.3 Journal trimming, compaction floor, and version-table GC

- **Trim advice**: before each heartbeat the leader aggregates the `applied` vectors acknowledged in the previous heartbeat round (minimum per origin) and accounts for `Journal.OfflineGraceMinutes` (default 30 minutes): online nodes and non-reporting nodes still inside the grace window count as 0 to block trimming, while offline nodes beyond the grace window stop blocking (their lag is logged); `OfflineGraceMinutes = 0` blocks trimming forever for offline nodes. The merged result is carried as trim advice in the next `Heartbeat.applied`; when there is no previous ack round (for example the first heartbeat), participating nodes inside the grace window are treated as 0 because they have not reported yet.
- **Per-node trimming**: every node calls `trimJournals` every 30 seconds. For each origin, `safe = min(local applied, trimAdvice[origin])`; the time target is `min(safe, journalWallCutoff(now - RetentionHours))`, and the count target is `journalCountCutoff(MaxEntries)` (when an origin exceeds `Journal.MaxEntries`, only the newest entries are kept regardless of offline nodes, with overflow covered by snapshots). The larger target is applied only past the current floor via `trimJournal`, which deletes journal entries `seq <= target` and writes `_sync_compaction(origin, seq, wall, logic)` in the same transaction (`(wall,logic)` from the deleted entry with the largest seq; JSON uses `js_state` key `floor:<origin>`).
- **Version-table GC and guard**: `retentionHlc = min(floor (wall, logic) across all seen origins)`; GC is skipped whenever any known origin lacks a floor. Versions for every column of live rows and tombstones still needed for LWW are retained; reclaimable `_sync_cells` rows have `(tbl,key)` no longer in the current business table (or column removed from schema) and `(wall,logic) <= retentionHlc`. Applying a remote write with no local version record and incoming `(wall,logic) < retentionHlc` drops it as a stale write on a compacted tombstone and increments `staleRejected`.
- **Trimmed range handling**: `Vectors` carries each origin's `floorSeq`; detecting local applied below the peer floor or a request range already trimmed switches to the `SnapshotManifest` flow instead of silently returning an empty range.

### 3.5 Aggregate Tables (TimeFold)

TimeFold tables are registered with the sync layer as `@timefold:<name>`, with bucket keys as row keys. With synchronization enabled:

- Native incremental SQL (`col = col + delta`) becomes "read current value, then write the absolute value" on the capture path, so every change carries a complete absolute value instead of a relative delta;
- Remote application writes that absolute value directly under LWW, so concurrent accumulation across servers is not amplified by duplicate application;
- TimeFold registers its schema automatically on `open`, requiring no changes in business modules.

### 3.6 Observability and Metrics

`SyncRuntime` maintains in-process atomic counters, and `SyncRuntime::metrics()` returns a `SyncMetrics` snapshot: `applyRows` (rows applied that actually changed local state), `applySkipped` (rows skipped after losing LWW/tombstone comparison), `staleRejected` (rows dropped below the compaction retention floor; also kept per dataset in `DatasetState::staleRejected`), `policyRejected` (remote or local writes rejected by table policy), `journalTrimmed` (journal entries deleted by trimming), `cellGcRows` (rows removed from `_sync_cells` by GC), `snapshotRowsSent` / `snapshotRowsReceived` (rows sent/received in snapshot pages), `verifyFailures` (failed handshake/batch/manifest/page/identity verifications), `rateLimited` (ingress, concurrent-handshake, and rate-limit rejection hits), `digestMismatches` (digest mismatches detected), `fenceAcquired` / `fenceRejected` / `fenceTimeouts` (Fence readiness, rejection, and timeout counts), `lastApplyLagMs` (clamped positive difference between local time and HLC wall when the latest remote ChangeSet was received), `lwwOverwrites` (cells where a remote version from a different node replaced an existing cell), `snapshotBytesSent` / `snapshotBytesReceived` (snapshot page bytes sent/received), `repairThrottled` (page-request rounds deferred by `Repair.MaxInboundSnapshotBytesPerSecond`), plus per-dataset fields in `datasets`: `applied` (maximum local applied seq across origins), `floors` (number of origins with compaction floors), `journalEntries` (estimated existing journal range entries), `cellRows` (current `_sync_cells`/`js_cells` row count), and `appliedVector` / `floorVector` carried for diagnostics. `SyncRuntime::diagnostics()` renders a single line of text (`Text`, with multiline `dataset ...` details) or single-line JSON (`Json`, aligned with `metrics()`) according to `Diagnostics.Format`; `diagnosticsJson()` always returns JSON for log collection or external scraping. Cluster connectivity/role diagnostics are logged periodically (about 30 seconds) by `SyncControl::logClusterProbe()` with online count, role, leader, term, epoch, parent/temporary parent, and offline nodes.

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
- **Unique-key conflict winner rule**: when different nodes insert the same canonical row key concurrently, no business-level merge occurs; cell-level LWW decides per cell, and the larger version `(fence, wall, logic, node)` wins (`fence = 0` when Fence is off; then `wall`, `logic`, `node`). Unique-key/index constraints are a business-layer responsibility, and the losing insert may be represented by the winning value after convergence.
- **When to use each policy**: `SingleWriter` suits globally single-owned switches or whole-table single-writer tables; `KeyOwner` suits per-row shared mutable state that must not lose updates (balances, inventory, orders, counters); `LocalOnly` suits local caches, logs, and node-local state; `Lww` suits commutative independent fields (player profiles, notices, set membership). Policies constrain only the sync layer and do not replace business transactions or authorization checks.

### 3.8 Player Write Fence (PlayerFence, optional)

`PlayerFence.Mode` defaults to `Off`. With `BestEffort` or `Quorum`, the leader assigns each `xuid` a monotonic epoch `fence = (term << 32) | counter` (the counter increments within a term; counter overflow or excessive term rejects the grant with a warning), and each node persists `xuid fence holder` lines in `fences.txt` under its runtime data directory.

- **Acquisition**: `SyncRuntime::claimPlayer(xuid, uuid)` calls `SyncControl::requestFence(xuid)` after local identity mapping and table claiming. A non-leader routes `FencePrepare(flag=true)` to the current leader; the leader with a valid lease generates a new fence and persists it locally. `BestEffort` broadcasts `FenceGrant(flag=false)` immediately; `Quorum` broadcasts `FencePrepare(flag=false)`, and nodes persist and reply with `FencePromise(flag=true)` (carrying the minimum local applied vector across origins as the sealing watermark) only when the message comes from the current-term leader and the local fence is not higher. Once a majority (including itself) has promised, the leader takes the per-origin minimum watermark, persists, sends `FenceGrant(flag=true)` to the holder, and broadcasts `FenceGrant(flag=false)`; failure to reach quorum fails after `PlayerFence.TimeoutMs`.
- **Readiness and local writes**: the holder creates a `FenceWait` on grant and `tick` marks the `xuid` ready only after its local applied vector covers the sealing watermark (timeout increments `fenceTimeouts`); `Quorum` requires readiness before writes. On canonical player rows (`x:<xuid>`), capture calls `authorizePlayerWrite` before writing `_sync_journal`: the node must be the current holder with a non-zero fence, and `Quorum` also requires readiness; otherwise the local transaction rolls back and increments `fenceRejected`, while success stores the fence in `row.fence`.
- **Remote application**: remote player rows carrying `row.fence` call `acceptRemoteFence`: when the local node knows a fence for that xuid and `row.fence` is lower, the row is rejected and counted in `fenceRejected`; an unknown xuid is accepted. With Fence enabled, `CellVersion` compares `fence` first, then `wall/logic/node`; non-player rows have fence 0.
- **Boundaries and risks**: `BestEffort` does not wait for majority confirmation or watermark catch-up, so partitions can produce multiple holders; it only reduces handoff races. `Quorum` rejects player writes without a majority. Local writes and business side effects already completed by an old holder during a partition are not undone automatically, and its stale-fence remote rows are rejected after reconnection, so business code must accept write-failure/rollback semantics and write via canonical player keys. Disabled by default.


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
| `Datasets` | eight built-in databases | Dataset names to synchronize: built-in SQLite datasets as `data:<file stem>` (e.g. `data:settings`; legacy bare names like `settings` are normalized automatically), JSON datasets as `json:cdk` / `json:notice` / `json:script` / `json:playerdata` (must be added explicitly; not in defaults); replicated in full without sharding |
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
4. Back up the `data` directory before enabling it for the first time. Existing data on each node is merged during the first sync through journal replay or per-origin signed snapshots; snapshots replace only cells owned by that origin, so whole databases are not wiped.

### 5.1 JSON Dataset Synchronization

The four JSON datasets reuse the same election, static-spine batch flooding, anti-echo, snapshot, and watermark protocols (`ChangeSet` / `RowChange`). `JsonSyncSource` (`kind = "json"`) handles persistence and merging, storing its state in a separate `data/sync/json_sync.db` without changing the original JSON files or adding reserved keys:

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

The sync protocol is built on [libsodium](https://doc.libsodium.org/) primitives (the maintained, third-party-audited NaCl library) with handshake version 3. Its cryptographic design mirrors TLS 1.3 (`TLS_CHACHA20_POLY1305_SHA256`) while using XChaCha20's 24-byte nonce to eliminate nonce-reuse risk. Custom stream-cipher + HMAC framing and shared single-symmetric-key impersonation have been removed.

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
- **Thread and exception safety**: `SyncService` receives its executor and transport through `SyncNodeDeps`; the default `AsioExecutor` runs `Transport.IoThreads` (default 2) I/O threads plus `Transport.WorkerThreads` (default 4) worker threads on an `asio::thread_pool`, while `AsioTransport` runs one internal `io_context` thread for accept/dial callbacks. Handshake, verification, batch application, snapshot materialization/install, and digests run on workers or under dataset serialization. `stop()` cancels maintenance timers, closes connections/transport, resets the executor, and joins I/O and worker threads, leaving no untracked threads; handshake, read-loop, control and data dispatch entry points catch exceptions so malformed input or resource errors cannot trigger `std::terminate`. Frame decoding validates row, cell and vector counts against the remaining byte budget, so forged count prefixes cannot cause oversized preallocation.
- **Data-plane controls**: frames require strictly contiguous `seq` and valid AEAD tags. Remote change origins must be in `Nodes` and self-origin loops from our own `nodeId` are rejected; changes whose HLC wall clock deviates from local time by more than `MaxHlcSkewMs` are rejected to prevent clock-poisoning lockups. Batches must pass origin header Ed25519 signature and Merkle root/partial proofs; snapshots must pass the origin manifest signature, page hashes, and Merkle root; parser counts are validated before allocation. Snapshot page requests are throttled by the `Repair.MaxInboundSnapshotBytesPerSecond` token bucket, `Repair.MaxInboundSnapshots` limits concurrent inbound snapshots, and `Repair.SnapshotStageBytes` bounds staging and materialization. Restricting source IPs to cluster peers via firewall/security groups is still strongly recommended.
- **Long-lived connection lifecycle**: frames are read in real 16 KiB chunks with a 1.5-second stall timeout per chunk (`kFrameStallMs`), so a peer that declares a huge frame without sending the body is disconnected without any pre-allocation; writes stall out after 5 seconds, and connections that deliver no frame for 60 seconds are reaped; warnings are throttled to one per key per 5 seconds so attack traffic cannot flood the log disk.

### 7.5 Control-plane identity binding

- Direct unicast messages (`msgId == 0`) must have `sourceNode` equal to the authenticated connection identity `conn->nodeId`; `PreVoteRequest` / `PreVoteResponse` / `VoteRequest` / `VoteResponse` must carry `nodeId` equal to `sourceNode` with the candidate/voter distinct from the local node, and `Heartbeat` must have both `nodeId` and `leaderId` equal to `sourceNode`, all inside the `Nodes` whitelist; multi-hop forwarded messages keep the original `sourceNode` along the tree path and rely on quorum vote proofs plus the trusted-node boundary.
- **Persisted election state and corruption blocking**: `term` and `votedFor` are atomically persisted to `election_state` in the runtime data directory; term increases and vote grants are persisted before updating memory or replying. A corrupt file logs an error and blocks starting elections, granting pre-votes/votes, and accepting higher terms instead of silently resetting to 0 and breaking Raft election safety.
- **Pre-vote boundary**: `PreVoteRequest` uses prospective term `term + 1`, and voters do not change their term/vote state or write to disk; they sign approval only when not `Leader`, without a valid leader heartbeat within `ElectionTimeoutMinMs`, with a higher prospective term and a candidate log key not behind their own. Long-partitioned or restarted lagging nodes therefore cannot inflate cluster terms or disrupt a healthy leader by repeatedly pre-voting; a real election starts only after a pre-vote majority.
- **Log-freshness comparison**: `PreVoteRequest` / `VoteRequest` carry `{latest observed HLC, max applied/local seq}` plus the applied vector; with multi-origin data, a candidate is up to date when that total-order key is not less than the local key, avoiding per-origin dominance deadlocks under local writes.
- **Fence identity checks**: `FencePrepare` / `FencePromise` / `FenceGrant` require `sourceNode == nodeId` inside the `Nodes` whitelist; prepare messages are accepted only from the current-term leader and fence values only increase, persisted to local `fences.txt`; `LeaseRequest` retains only its enum number and has no handler. Every origin-based decision in snapshot and delta handling only recognises nodes inside the `Nodes` whitelist.
- **Election proofs**: every `VoteRequest` carries the candidate's self-vote signature over `(term, candidate = self)`; affirmative `PreVoteResponse` and `VoteResponse` messages carry Ed25519 signatures over `(prospective term, candidate)` and `(term, candidate)` respectively; after collecting a quorum a candidate attaches those `VoteProof` entries to `Heartbeat`. Receivers verify that signers are whitelisted `Nodes`, have configured or pinned public keys, and that signatures bind the current term and candidate/leader identity before requiring the deduplicated count to reach quorum; otherwise the message is dropped with a throttled warning. A node holding only one valid identity can no longer skip voting to proclaim itself leader or forge valid heartbeats/votes.
- **Lease and step-down**: the `Leader` refreshes `lastQuorumAt` only when deduplicated heartbeat ack nodes plus itself reach quorum; beyond `Election.LeaseTtlMs` without quorum confirmation it steps down and logs `stepped down ... (quorum lost)`. `Ready` only validates identity and no longer carries or mutates term/leader; `VoteResponse` is processed only by a `Candidate`, `Leader` ignores unsolicited `VoteResponse` frames even with a higher term, and `Heartbeat` requires valid quorum vote proofs, persists a higher term, steps down to `Follower`, and adopts the new leader.

### 7.6 Security Analysis and Threat Boundaries

| Threat | Controls |
| --- | --- |
| Non-member connections / MITM / downgrade | Handshake v3 mutual Ed25519 authentication + X25519 ECDHE PFS + HKDF-SHA256 (with PSK) + XChaCha20-Poly1305; legacy versions rejected; 64 KiB handshake frame cap, absolute stall timeout, concurrency and per-IP token-bucket limits; TOFU pins are persisted only after signature, PSK, and the encrypted confirmation frame all succeed |
| Forged or tampered changes | Local capture signs every `ChangeSet` with Ed25519; sealing an `OriginBatch` zeroes leaf signatures and authenticates with the origin header Ed25519 signature + domain-separated BLAKE2b Merkle root; receivers verify against configured/pinned origin keys and check `dataset/origin/seq` continuity, leaf count, payload budget, and row structure; relays cannot forge or swap leaves |
| Cross-dataset / cross-origin replay | ChangeSet signatures bind dataset name, origin, seq, and HLC; batch header signatures bind domain tag, dataset, origin, first/last seq, leaf count, total bytes, and root; snapshot manifest signatures bind dataset/origin/generation/watermarkSeq/pageCount/totalBytes/root; session layer adds contiguous seq, AEAD, epoch, and automatic rekey against replay |
| Malicious member forging other origins or snapshots | Public keys are bound to `NodeId` and `origin == self` limits change origin; each node exports snapshots only for its own origin, manifests must be signed by the origin, and pages are fetched only from that connection; page hashes and root reject truncated or substituted pages; `IdentityAnnounce` must be self-signed and consistent with configured/pinned keys, conflicts count in `verifyFailures` |
| Resource exhaustion / decoding attacks | Handshake and generic frames have hard caps and byte-budget checks; `OriginBatch` <=128 leaves, `Pack` <=32 envelopes and <=1 MiB, snapshot <=16384 pages and total bytes <=`SnapshotStageBytes`; pending 512 per origin, batch cache 512 entries, seen-pack dedup 1024, flood dedup 4096, deferred packs 64; connection queues cap control at 256 KiB and total at `QueueBytes`; snapshot fetch is rate-limited and concurrency-limited |
| Election disruption / forged term | Pre-vote requires a majority without changing voter state; real votes, pre-vote responses, and heartbeats carry Ed25519 proofs bound to `(term, candidate/leader)` and require quorum; healthy leaders reject/ignore high-term `VoteResponse` via lease, and `Heartbeat` requires quorum proofs; corrupt election state blocks elections and voting |
| Clock poisoning | `MaxHlcSkewMs` bounds every remote change HLC (including row-level and per-cell versions); handshake timestamps are bounded by `HandshakeClockSkewMs`; out-of-window batches are not applied |
| Silent disk corruption / same-watermark divergence | Periodic `DigestSummary` comparison detects differing content at the same watermark, logs, and requests ranges or snapshots; snapshot installation requires page hashes, root, and manifest signature and keeps `applied <= watermarkSeq` monotonic |
| Concurrent player handoff writes (optional) | `PlayerFence.Quorum` persists a new fence on a majority before granting the holder, and the holder waits for local watermark catch-up; stale holder writes during a partition are rejected by row-level `fence` and counted in `fenceRejected` |

**Security boundary**: a node holding a valid member key can still write arbitrary data for its own `origin` and can cause denial of service by dropping or refusing to forward traffic; Fence only constrains who is allowed to write player rows and cannot stop a compromised node from writing wrong values while holding the fence, nor can it undo local business side effects already produced by an old holder during a partition.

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

JSON datasets do not add these tables to business databases; they live in `data/sync/json_sync.db`: `js_cells` (slot LWW versions and tombstones with a `fence` column), `js_journal` (change journal), `js_applied` (per-origin watermarks), and `js_state` (HLC, baseline flags, and `floor:<origin>` compaction watermarks).

Sync-related files under the runtime data directory (`dataDir` passed to `SyncRuntime::configure(config, dataDir)`):

| File | Contents |
| --- | --- |
| `sync/identity.db` | Local `uuid <-> xuid` mapping and player names (never synchronized) |
| `sync/node_identity.key` | Local Ed25519 long-term seed (hex, atomic write; corrupt file refuses startup) |
| `sync/trusted_nodes.json` | TOFU/pinned peer public keys (corrupt file refuses startup) |
| `sync/json_sync.db` | JSON dataset slots, journal, watermarks, and compaction floors |
| `election_state` | Atomically persisted current `term` and `votedFor` (`LOI-SYNC-ELECTION-V1 <term> <votedFor>`) |
| `fences.txt` | Player Fence table, one `xuid fence holder` line per row (local view) |

Key log lines:

- `DatabaseSync node <id> became leader at term <term>`: this node became leader;
- `DatabaseSync node <id> stepped down at term <term> (quorum lost)`: the leader did not confirm a heartbeat-ack majority within its lease and stepped down;
- `DatabaseSync discovered leader node <id> at term <term>` / `DatabaseSync leader changed from node <old> to node <new> at term <term>`: leader discovered or changed;
- `DatabaseSync election state file is corrupt`: the election state file is corrupt and the node refuses to start elections or grant votes until `election_state` is repaired/cleared;
- `DatabaseSync connected to node <id>` / `DatabaseSync disconnected from node <id>`: secure connection established/closed;
- `DatabaseSync schema mismatch for <dataset>.<table> from node <id>, dataset rejected`: schema fingerprint mismatch; that dataset is blocked on the connection;
- `DatabaseSync installed snapshot for dataset '<name>' from origin <id>`: per-origin snapshot installed;
- `DatabaseSync snapshot staging expired for <dataset> origin <id>`: snapshot staging exceeded the resume window and was discarded;
- `DatabaseSync has an even number of voters (...)`: even voter count; switch to an odd number when possible;
- `DatabaseSync dataset '<name>' is excluded from synchronization`: an unsupported dataset was configured;
- `DatabaseSync node Ed25519 public key: <hex>`: local identity key at startup; `DatabaseSync pinned first-seen public key for node <id>: <hex>` indicates first-use TOFU pinning.

Common issues:

| Symptom | What to check |
| --- | --- |
| Nodes never connect | Check `Nodes` addresses/ports, TCP reachability, matching `Secret` values, and duplicate `NodeId` values |
| Configuration error and sync does not start | `validate()` requires `Secret` of at least 32 bytes with sufficient entropy, `Nodes` containing this node, non-zero ports, and election timeout min <= max; use an odd voter count |
| A table never converges | Make sure the table is opened and registered via `TypedTable::open`; check that both sides use the same table version and type name; if a schema mismatch log appears, align schemas and reconnect |
| No leader for a long time after the leader dies | Check whether surviving nodes still form a majority; inconsistent membership causes split votes; on `election state file is corrupt`, repair or delete the damaged `election_state` and restart |
| Leader still online but reported as stepped down | Check whether heartbeat acks cover a majority within `Election.LeaseTtlMs`, network latency/partitions, and static spine connectivity (backup/temporary parent links may need time to form when the primary parent is unreachable) |
| Snapshots keep triggering | A node has been offline for a long time or catches up too slowly, so required journal entries were trimmed; expected self-healing behavior; if staging frequently expires or `repairThrottled` rises, review `Repair` limits and page settings |
| Digest mismatch warnings | Same-watermark content divergence detected; nodes automatically request ranges or calibrate via snapshots. Persistent mismatches warrant checking disk integrity and unusual version writes |
| Player writes rejected by Fence | Check `PlayerFence.Mode`, majority availability, the current holder in `fences.txt`, and local catch-up readiness; rejecting player writes without a majority is expected in `Quorum` mode |
| `json:*` data does not sync | Ensure every node explicitly lists the matching `json:cdk` / `json:notice` / `json:script` / `json:playerdata` in `Datasets` (absent by default) and `DatabaseSync.Enabled` is `true` |
| Remote `playerdata` not written to disk | This node has no `xuid → uuid` mapping for that player yet. Data is staged safely in `json_sync.db` and merges into `player-<uuid>` when the player joins and `claimPlayer` runs |

## 9. Capacity and Performance Budget (30 Nodes)

The following reflects current implementation limits and budgeting guidance; it is not a hard throughput guarantee — measure with benchmarks and `diagnostics()`.

| Item | Current implementation and budget |
| --- | --- |
| Steady-state connections per node | Static B-ary spine tree: `1 parent + <=5 children = <=6` (30 nodes, height 2); during primary-parent failover one extra temporary edge (worst-case <=8 while the stale link is not yet reaped) |
| Threads per node | `Transport.IoThreads = 2` I/O threads + `Transport.WorkerThreads = 4` worker threads + 1 internal `AsioTransport` accept/dial thread; does not grow with connections or datasets |
| Batch signing and verification | One Ed25519 author signature per locally captured `ChangeSet` (usually one transaction, possibly multiple rows) written to the journal; one header signature per sealed `OriginBatch` (`<=128` leaves); relays and receivers verify one header signature per batch, with per-leaf Merkle proof verification for `PARTIAL` batches |
| Transport encryption | One XChaCha20-Poly1305 seal per `Pack` (`<=32` envelopes or 1 MiB plaintext); one AEAD seal per control/heartbeat/snapshot page frame |
| Reading and forwarding | Hot-path forwarding does not read SQLite; sealing reads the journal once and caches the batch record; `RequestRange` uses the batch cache when possible and reads journal plus proof construction otherwise; relays neither re-sign nor rewrite leaves |
| SQLite commits | Contiguous batches for one `(dataset, origin)` commit in one transaction (`applyBatchMany`); different origins within the same pack commit separately |
| Send queues | Per-connection control cap 256 KiB (reserved), data+snapshot share `QueueBytes` default 4 MiB; a full control queue closes the connection, while data/snapshot frame drops recover through vectors, retries, or snapshot paging; callers never block on the queue |
| Snapshot memory | Provider `mSnapshotOut` keeps only the latest materialization per dataset (each request <= `SnapshotStageBytes`, default 64 MiB); receiver limits active inbound snapshots to `MaxInboundSnapshots = 2`, each staged in memory up to 64 MiB |
| Memory bounds | Per-connection queues <=4 MiB (plus 256 KiB control); frame <= `MaxFrameBytes` (8 MiB); pack plaintext <= `PackBytes` (1 MiB); pending 512 per origin; batch cache 512 entries (64 per key); seen-pack dedup 1024; deferred packs 64; snapshot pages <=16384 |

With 30 nodes on a LAN, height 2, and fan-out 5, each node amplifies data across at most about 5 edges instead of 29 direct links; each batch costs one Ed25519 verification plus modest BLAKE2b/AEAD work, while SQLite batch commits and the per-dataset single writer are usually the primary bottleneck. The design target for small-change propagation is p50 < 10ms and p99 < 50ms (to be confirmed by benchmarks); use `Diagnostics` plus `SandboxScaleTest`/`SandboxRecorderTest` to establish baselines.

## 10. Design Trade-offs, Risks and Limitations

- **Topology root hotspot**: the spine root is always the minimum `NodeId`, carrying higher forwarding bandwidth than leaves. With fan-out 5 and height 2 for 30 nodes, traffic amplification is bounded by fan-out; a capacity-limited root must be addressed through member ID layout or `Spine.Fanout` planning — there is no runtime dynamic tree or membership change.
- **Tree connectivity and partitions**: the static tree keeps only parent/child links. When the root is isolated, siblings rely on backup-parent dialing and temporary parent edges; before the stale primary socket times out, the backup link may not exist yet, which can starve heartbeat acks and trigger leader step-down — a deliberate lease safety choice (step down when a majority cannot be confirmed).
- **Control plane relies on the leader**: heartbeat watermark aggregation, trim advice, and player Fence depend on the leader. While the leader is unavailable these control flows pause, while data-plane local writes and flooding continue and resume after election.
- **Origin-only snapshots**: signed manifests and pages come only from the `origin` node itself; no other node caches or re-signs snapshots. If an origin stays permanently offline, its historical cells cannot be recovered automatically and require the origin to return or an offline rebuild.
- **Batch window and size limits**: `BatchWindowMs` defaults to 2ms, trading a little latency for batch size; a single `ChangeSet` must fit the `PackBytes` budget (capture rejects local changes larger than `packBytes - 512` and rolls back), so oversized values must be split by business code or the limit raised.
- **Local capture signing overhead**: to support journal replay and legacy `ChangeBatch`, capture still signs every `ChangeSet` with Ed25519; header signing adds per-batch authentication overhead, and there is currently no option to disable per-`ChangeSet` signatures.
- **SQLite single writer**: batch commits and bulk binding reduce constant overhead, but each dataset remains bound by SQLite's single writer and durability. `ConnectionPool` uses WAL, `synchronous=NORMAL`, `busy_timeout`, and prepared statements; `Transport.DurableWrites` is only mapped from configuration and does not change connection-pool durability behavior.
- **Strict schema matching**: if a table fingerprint differs after `SchemaList` exchange, the dataset is added to `blockedDatasets` on that connection and subsequent frames are rejected; upgrade table schemas consistently across nodes and reconnect.
- **Fence touches the write path**: `Quorum` mode requires business code to accept player write failures/rollbacks without a majority, and local business side effects produced by an old holder during a partition are not undone automatically; `BestEffort` is not partition-safe. Fence state lives in local `fences.txt`, and Fence messages carry no separate Ed25519 signature, relying on authenticated connections, identity checks, and the trusted-member boundary.
- **Digests and trimming depend on reachability**: digests are exchanged only between connected neighbours; long-isolated nodes catch up after reconnection via `Vectors`, digests, and snapshots, while floors may already have advanced and trigger snapshots.
- **Protocol compatibility surface**: there is a single protocol stack (handshake v3); `TreeUpdate`/`LeaseRequest`/`LeaseGrant`/`Redirect`/legacy `Snapshot*` enums no longer participate in active flows, so cluster nodes must be upgraded together.

## 11. Tests and Deterministic Sandbox

### 11.1 Test Files and Coverage Matrix

Unit, protocol, and cluster tests under `tests/common/data/sync/`:

| File | Coverage |
| --- | --- |
| `SyncStorageTest.cpp` | `SyncCryptoTest` (SHA-256/HMAC-SHA256/ChaCha20 vectors); `SyncProtocolTest` (`ChangeSet`/`SyncMessage` round trips, `SecureSession` tamper/replay rejection); `SyncStorageTest` (nested transaction merge/rollback discard, two-database convergence and player claiming, TimeFold absolute-value capture/application, compaction floors and journal extent advancement, paginated snapshots matching whole results, version-table GC and stale-write guards, bulk version preload on regular and TimeFold tables, `LocalOnly`/`SingleWriter`/`KeyOwner` policies and `explainRow`, metrics and `diagnostics()` text, config validation, two-node/two-dataset convergence and `start`/`stop` thread cleanup) |
| `SyncSecurityTest.cpp` | Protocol security paths (handshake v3): RFC 5869 HKDF-SHA256 vector, Ed25519 identity persistence and tamper rejection, X25519 ECDH binding with PSK and signatures (`authProof`, responder/initiator signing payloads, legacy version rejection), `SecureSession` type hiding/tamper/replay/cross-rekey, TOFU first-use pinning and restart lock-in, ChangeSet dataset signature binding and tamper detection, snapshot watermark proof and `VoteProof(term,candidate)` proof |
| `SyncFuzzTest.cpp` | Six deterministic fuzz suites: handshake codec mutation, `SyncMessage`/plain frame mutation and re-encoding, ChangeSet/schema codec mutation, `BatchEnvelope`/`Pack` corruption rejection, `SecureSession` tamper/truncation/replay, snapshot manifest and Merkle proof tamper rejection |
| `JsonSyncTest.cpp` | JSON sync: local diff and journal trimming, CDK `player`/`player_xuid` concurrent set union and idempotent replay, invalid-row skipping without blocking `seq`, journal/snapshot consistency with monotonic watermarks, per-origin snapshot filtering with row versions, paged snapshots matching whole results, `playerdata` staging/claiming/fallback-key migration |
| `SyncConfigTest.cpp` | Defaults matching documentation, enabled validation, JSON diagnostics format, inbound snapshot rate-limit bounds, duplicate NodeId, port derivation and missing-self completion, underivable ports, low-entropy Secret, transport/repair bounds, unknown and valid table policies |
| `SyncDiagnosticsTest.cpp` | Complete `Text`/`Json` fields, dataset vectors, JSON escaping and parse round-trip, empty-vector omission |
| `SyncRateLimiterTest.cpp` | Token bucket unlimited/zero-byte/burst/refill/one-second cap/oversized-page full-bucket requirement/clock regression/reconfigure reset |
| `SyncOwnershipTest.cpp` | `ownershipScore` determinism and node sensitivity; `selectRowOwner` order independence, key spread, no-usable-node fallback |
| `SyncLoopbackTest.cpp` | Two independent `SyncRuntime` instances converge over the real asio transport |

Deterministic sandbox cluster tests under `tests/common/data/sync/cluster/`:

| File | Coverage |
| --- | --- |
| `SandboxSmokeTest.cpp` | Two-node convergence and propagation, identical event hash for same seed, three-node discovery/propagation/restart data retention |
| `SandboxDeterminismTest.cpp` | Same seed replays identical event hash and state vector; different seed still converges |
| `SandboxElectionTest.cpp` | Restarted old leader learns new term, isolated leader steps down and switches after reconnect, split vote without quorum until heal, minority cannot form a second leader, isolated follower pre-vote does not inflate term, leader steps down with quorum-lost log while partitioned, single node elects itself, corrupt election state blocks election, restarted node keeps persisted term |
| `SandboxFailoverTest.cpp` | Stopping the leader elects a new one and writes resume; restarted node catches up offline writes |
| `SandboxFaultTest.cpp` | Partition heal converges both sides; loss/latency/reorder/duplicate still converge |
| `SandboxConvergenceTest.cpp` | Five-node concurrent writes converge by LWW; `KeyOwner` rejects non-owner and accepts owner writes |
| `SandboxOwnershipTest.cpp` | Offline owner rejects writes and keeps row ownership |
| `SandboxSnapshotTest.cpp` | Late node installs snapshot with throttling, mid-snapshot restart resumes, provider disappearance resumes, multi-dataset/multi-origin under throttle, empty snapshot advances applied after trimming, manifest/page proofs reject tampering and forgery |
| `SandboxSecurityTest.cpp` | Wrong PSK, TOFU pin mismatch, swapped identity files, corrupted handshake signature retry, handshake stall timeout retry, replayed handshake frame, injected garbage frame closes and recovers, corrupted application frame rejected and recovers |
| `SandboxTransportTest.cpp` | Partial reads and cross-chunk framing, backpressure would-block/resume, truncated write closes after partial bytes, dial failure report/retry, fragmented writes with backpressure converge, truncated frame recovers, dial retries when peer starts later |
| `SandboxRecorderTest.cpp` | Recorder generates replayable scripts; randomized workloads (writes/time advance/node start-stop/fault injection) converge without forks across 50 seeds |
| `SandboxScaleTest.cpp` | 5/10/20/30-node convergence within virtual-time and message budgets (10/20/30 are named `Slow` and run by default; use `--gtest_filter=-*Slow*` to skip) |

Build the server target in debug mode as described in the [Testing Guide](./testing.md); tests run automatically when the server starts:

```bash
xmake f -m debug --target_type=server -y
xmake -y
```

### 11.2 Sandbox Architecture

`tests/common/data/sync/sandbox/` provides a single-process deterministic sync cluster sandbox, with cluster cases under `tests/common/data/sync/cluster/`. The sandbox constructs N real `SyncRuntime` nodes inside one test process while replacing time, randomness, networking, and executors with injectable implementations, so failures and convergence can be replayed deterministically in virtual time. It does not simulate the protocol: nodes execute the real production sync code.

- Each node is an independent `SyncRuntime` with its own data directory, per-dataset SQLite files, `IdentityStore`, `SyncSourceRegistry`, and log sink; transport uses real frame codecs, handshake, Ed25519/X25519, and AEAD session encryption.
- Node dependencies are injected through `SyncNodeDeps`: virtual clock, deterministic random, sandbox executor, in-memory transport, and sandbox log sink; `SandboxScheduler` runs on the test thread and node logic executes in fibers.
- Main components:

| File | Responsibility |
| --- | --- |
| `SandboxFiber.{h,cpp}` | Stackful fibers: Windows Fiber API, POSIX `ucontext`, 128 KiB stack |
| `SandboxScheduler.{h,cpp}` | Ready queue, unified event priority queue, virtual clock, task/event recording, strict mode, `runFor` |
| `SandboxClock.{h,cpp}` | `ISyncClock`: `sleepUntil` blocks the current fiber, `wakeAll` wakes all sleepers |
| `SandboxRandom.{h,cpp}` | `ISyncRandom`: xoshiro256** seeded by splitmix64, one shared random stream per sandbox |
| `SandboxExecutor.{h,cpp}` | `ISyncExecutor`: each `postWorker`/`postIo`/timer callback becomes one fiber task |
| `SandboxNetwork.{h,cpp}` | Listener table, in-memory connection pairs, `SandboxSocket`/`SandboxTransport`, and fault policies |
| `SandboxLog.{h,cpp}` | `ISyncLogSink` collecting per-node logs (`sandbox.logs()` reads them) |
| `Sandbox.{h,cpp}` | Cluster facade: node lifecycle, multi-dataset read/write, convergence checks, event hash |
| `SandboxRecorder.{h,cpp}` | Records operations and emits replayable C++ test scripts |
| `SandboxSupport.h` | Fixed keys, dataset constants, node config generation, temp-directory prefix |

Default node configuration: `enabled = true`, `nodeId = 1..N`, a fixed 64-hex-character PSK, `nodes` listing every member, `datasets = {"data:test"}` (extendable via `SandboxOptions::datasets`), `bindAddress = "127.0.0.1"`, and ports derived from a per-sandbox base port plus node id. Each node directory holds per-dataset SQLite files, `sync/identity.db`, `sync/node_identity.key`, and `sync/trusted_nodes.json`, with `election_state`, `fences.txt`, and `sync/json_sync.db` created as needed. Identities are generated through `SandboxRandom` and written during sandbox setup; restarting a node reuses the directory, identity, and persisted state.

Production paths are unchanged: default `SyncRuntime()` uses `defaultSyncNodeDeps()` with the real clock, libsodium randomness, asio executor, and transport; `SyncRuntime::getInstance()` remains for `DatabaseSyncDriver` and existing tests.

### 11.3 Scheduling and Determinism Rules

The sandbox uses one test thread and one stackful fiber per task, without OS threads per node:

1. The ready queue is FIFO by ascending `wakeSequence`; each step runs one fiber until it blocks or finishes.
2. When the current fiber blocks it yields; all timed waits inside the sandbox go through the virtual clock.
3. When the ready queue is empty, the virtual clock advances to the next event time; timers, message delivery, and sleep expiry share a priority queue ordered by `(timeMs, sequence)`.
4. `runFor(ms)` advances virtual time to the target or until no pending work remains, never reading the real clock or calling `sleep_for`.
5. All random draws come from one `SandboxRandom` stream, so event ordering and random consumption order are fixed by the scheduler.
6. Strict mode (default on): `SandboxClock`, `SandboxSocket`, `SandboxExecutor`, and `SandboxRandom` fail the test immediately when called outside a scheduled task, catching missed blocking points or real-time dependencies.
7. A single `runFor` has a 5,000,000 operation cap and fails fast instead of hanging.

Event recording stores `(timeMs, nodeId, eventType, key)` for node start/stop, data writes, and network send/drop/duplicate/reorder/dial/reset changes; `Sandbox::eventLogHash()` hashes these events with FNV-1a 64-bit, and identical seed plus operations must produce the same hash.

### 11.4 In-Memory Network and Fault Injection API

`SandboxNetwork` keeps listeners keyed by `(address, port)`, uses `127.0.0.1` as `bindAddress`, and allocates ports from 25000 upward per sandbox instance. A matching `dial` creates a pair of `SandboxSocket` instances, each direction with an independent `deque<Chunk>`: `writeSome` accepts all bytes and creates a chunk with `readyAtMs`; `readSome` only consumes the head when `readyAtMs <= now`, returning `0` for would-block and `-1` for closed; `close` marks the peer closed, and the peer reads `-1` after draining arrived bytes.

Fault APIs via `sandbox.network()`:

| API | Semantics |
| --- | --- |
| `setLatency(ms)` | Adds delivery latency to data chunks and connection callbacks |
| `setDropRate(p)` | Drops written chunks probabilistically while the writer still returns success |
| `setDuplicateRate(p)` | Enqueues the same chunk twice probabilistically |
| `setReorderRate(p)` | Delays a chunk's `readyAtMs` by random milliseconds probabilistically |
| `partition({A}, {B})` | Drops cross-partition deliveries both ways without tearing links down |
| `heal()` | Clears partition rules |
| `blackhole(node, enabled)` | Drops all traffic to/from the node |
| `halfOpen(node, enabled)` | Keeps links but drops traffic both ways without closing |
| `setDialFailureDelayMs(ms)` | Delays dial failure callbacks to simulate connection timeouts |
| `setMaxWriteChunk(bytes)` | Caps bytes accepted per `writeSome`, creating real fragmented writes |
| `setMaxBufferedBytes(bytes)` | Caps unread peer buffering; `writeSome` returns `0` (would-block) when full |
| `corruptOnce(from, to, offset, mask, skip)` | Flips a byte in the next (or after skipping `skip`) write in that direction; negative offset counts from the end |
| `delayNextWrite(from, to, delayMs, skip)` | Delays delivery time of the next (or `skip`-th) write in that direction, for handshake timeouts |
| `captureFrameOnce(from, to, callback)` | Captures the next complete wire frame (4-byte length prefix + body) in that direction |
| `injectFrame(from, to, bytes, delayMs)` | Injects raw bytes in that direction; queued for the next connection when none is active |
| `truncateNextWrite(from, to, bytes)` | Closes that direction after sending the specified bytes, simulating a mid-write disconnect |
| `swapIdentity(a, b)` | Swaps the identity files of two sandbox nodes via the handler registered by `Sandbox` |
| `resetLink(a, b)` | Explicitly disconnects two nodes and closes both sockets |
| `resetAllLinks()` | Disconnects all current in-memory connections |

Partitions do not tear links down; reconnection and repair are driven by production timeouts, retries, vector exchange, and snapshots; use `resetLink` when a physical link reset is needed.

### 11.5 Authoring New Tests and Replay Scripts

Cluster cases live in `tests/common/data/sync/cluster/`; the test suite name matches the file name:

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

Common facade methods:

- `start()` / `startNode(id)` / `stopNode(id)` / `restartNode(id)`: start all nodes, start one node, stop, and in-place restart; data directory, identity, and persisted state are preserved.
- `runFor(ms)`: advance virtual time and schedule tasks until the target time or no pending work.
- `converged()` / `waitConverged(maxMs)`: check or advance until all nodes have identical data and applied vectors.
- `upsert(id, table, key, field, value)` / `read(id, table, key, field)`: local write/read through the node's own `BlockStore`, table schema, and capture path; table schemas are synchronously created on all nodes.
- `upsertIn(id, dataset, table, key, field, value)` / `readIn(...)`: multi-dataset variants.
- `trimJournal(id, dataset, origin, upTo)`: trim one node's dataset journal and advance the floor to trigger snapshot scenarios.
- `runtime(id)`: directly access a node's `SyncRuntime` for table policies, metrics, or diagnostics.
- `network()` / `scheduler()` / `logs()`: access the fault-injection network, scheduler, and per-node logs.
- `nodeDir(id)` / `port(id)`: node data directory and listening port for trust-store setup, corrupting `election_state`, or raw test-side connections.
- `messageCount()`: count recorded `net.send` events for scale message-budget assertions.
- `eventLogHash()`: event hash for deterministic replay assertions.
- `configureNodes`: callback in `SandboxOptions` to adjust each node's `SyncConfig` (e.g. snapshot limits, election timeouts, table policies).

`SandboxRecorder` records facade operations and emits a replayable C++ test script:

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

`SandboxRecorderTest.RandomizedWorkloadsConvergeWithoutForkAcrossFiftySeeds` mixes writes, time advancement, node start/stop, and fault injection across 50 deterministic seeds and asserts convergence and identical data across nodes, printing the replay script for failures.

### 11.6 Scale Tests, Fuzz Coverage and Limitations

Scale cases run as a node-count matrix (`SandboxScaleTest`): a 5-node regular case plus 10/20/30-node `Slow` cases asserting virtual-time and `net.send` message budgets during connection and write phases. `Slow` tests run by default in the full suite; skip them locally with `--gtest_filter=-*Slow*`.

Deterministic protocol/frame fuzzing lives in `tests/common/data/sync/SyncFuzzTest.cpp`, covering handshake, `SyncMessage`, ChangeSet/schema, batch/pack codec mutations, `SecureSession` tamper/truncation/replay rejection, and snapshot manifest/Merkle proof verification; all iteration counts are fixed source constants without environment variables.

Test authoring notes:

- Helper functions and types must use globally unique names (prefer a test-file or `sandbox_*` prefix) and avoid anonymous namespaces for `c++.unity_build` compatibility.
- Do not call sandbox clocks, random, sockets, or executors directly from the test thread; go through the `Sandbox` facade or `scheduler().runInline(nodeId, fn)`.
- Writes and reads execute SQLite synchronously under locks; do not perform real blocking waits inside fibers — use `runFor` to advance virtual time.
- Keep virtual-time budgets tight for new cases; large-node cases follow the `Slow` naming convention and stay in the default matrix, with gtest filters used for fast local loops.

Sandbox limitations:

- Single-process, single test thread only; no multi-process nodes, standalone node binaries, or extra xmake targets.
- SQLite and filesystem operations run synchronously inside tasks; the scheduler does not preempt fibers mid-SQLite call, so determinism depends on production code not introducing real blocking waits into sync APIs.
- Inbound/outbound snapshot state and some in-memory sessions live in memory; node restart drops incomplete snapshot sessions and renegotiates, while persisted business data, journals, identity, and `election_state` survive.
- Real asio transport thread counts are chosen by production `defaultSyncNodeDeps()` and the `AsioExecutor`/`AsioTransport` backends; the sandbox starts no extra threads.
- Strict mode rejects calls to sandbox clock, random, sockets, or executor from outside scheduled tasks; test-side operations must go through the `Sandbox` facade.
