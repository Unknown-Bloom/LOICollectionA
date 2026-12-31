# Database Sync Across Servers

> [!NOTE]
> This article describes the SQLite multi-server synchronization (`DatabaseSync`) introduced in LOICollectionA 1.19.0. This version synchronizes only SQLite datasets backed by `BlockStore`; `JsonStorage` is not wired in yet, and only the `json:` data-source prefix is reserved.

`DatabaseSync` turns the databases of several servers into a **decentralized-write, eventually consistent** cluster: every node reads and writes locally, the control plane elects a leader through a Raft-like process, and the data plane distributes logical changes hop by hop along a dynamically built tree. It combines streamlined parts of three mature techniques:

- **Control plane**: terms, randomized election timeouts, majority voting, heartbeats, and leader redirection (the essence of Raft);
- **Data plane**: leader as the tree root, nodes forwarding level by level along parent/child links (hierarchical tree broadcast);
- **Storage layer**: hybrid logical clock + cell-level LWW + delete tombstones (the minimal CRDT set).

## 1. Goals and Boundaries

| Goal | How it is achieved |
| --- | --- |
| Any node can write | Local transactions commit directly without waiting for election or network acknowledgement |
| Convergence after partitions | Each node keeps its own change journal; on reconnect, vector gaps are refilled or a snapshot is sent |
| No physical SQL replication | Only logical rows ("table + canonical row key + column values") are synced, then materialized locally into the block model and side tables |
| Consistent player identity across servers | Licensed `xuid` is the canonical identity; `uuid` is only a local mapping |
| Secure transport | Pre-shared key (PSK) handshake, ChaCha20 encryption, HMAC-SHA256 authentication, anti-replay |
| Low intrusion | Modules keep using `TypedTable` / `TimeFold`; the storage layer captures changes automatically |

Boundaries:

- The `behaviorevent` dataset does not participate in synchronization (event logs are large and strongly local); it is skipped with a warning if configured;
- Datasets prefixed with `json:` only produce a "not enabled yet" warning in this version;
- The member list is **static configuration**: every node lists all members (including itself) in `Nodes`; runtime membership changes are not supported;
- Synchronization is asynchronous and eventually consistent: local writes take effect immediately and other nodes converge after receiving changes; cross-server linearizable reads are not provided.

## 2. Architecture Overview

```txt
            Control plane (Raft-lite)                   Data plane (tree distribution)
   +----------------------------------+        +------------------------------+
   |  terms / election timeouts /     |        |  leader (tree root)          |
   |  majority votes / heartbeats /   |        |    |- follower A             |
   |  lease / Redirect(leader)        |        |    |    \- follower A1       |
   +----------------------------------+        |    \- follower B             |
                  |                            +------------------------------+
        elect a unique leader and               any local write -> up the parent chain /
        broadcast TreeUpdate                     down the subtree
```

### 2.1 Control Plane: Raft-lite Election

- Each node maintains a monotonically increasing `term`; the election timeout is randomized between `ElectionTimeoutMinMs` and `ElectionTimeoutMaxMs`, and the first node to time out starts a vote.
- A candidate requests votes from all members and becomes leader upon winning a **majority** (`floor(N / 2) + 1`); the leader periodically sends `Heartbeat` to keep authority and renew its local lease.
- A node steps down and rejoins elections when it sees a higher term or misses leader heartbeats for too long; after the leader goes offline, the remaining nodes elect a new one automatically.
- When a follower receives a control request that needs the leader, it returns `Redirect(leaderId)` pointing to the current leader; after a connection is established, both sides exchange `Ready`, table schemas, and applied vectors.
- An odd number of voting nodes is recommended so partitions can still form a majority; the runtime logs a warning when the voter count is even.

### 2.2 Data Plane: Hierarchical Tree Distribution

Once the leader becomes the tree root, it builds a distribution tree from **active connections** and broadcasts `TreeUpdate{term, treeEpoch, parent, children, backupParent}`:

- Members are placed in node-ID order into free slots of available parents until `Tree.MaxDepth` and `Tree.MaxChildren` are reached;
- Each node keeps data connections only with its parent, children, and backup parent, so a full mesh is unnecessary;
- A locally committed change is appended to the local journal and pushed to tree neighbors; after applying it, a node forwards it to its children, spreading the root's egress bandwidth across the tree;
- Nodes periodically exchange applied vectors `Vectors` with neighbors and request missing ranges with `RequestRange`;
- If the parent is unreachable, the child reattaches to `backupParent` within the same `treeEpoch`; after a leader change, the new leader increments `treeEpoch` and rebuilds the whole tree.

### 2.3 Conflicts and Convergence

- Each dataset maintains an independent change journal, where `(origin, seq)` uniquely identifies a `ChangeSet`; `seq` increases strictly per origin.
- A receiver applies only changes with `seq == applied + 1`; duplicate or stale `seq` values are ignored idempotently. Changes that arrive early are buffered while the missing range is requested from the peer.
- A whole `ChangeSet` is applied atomically inside one local SQLite transaction, so no partial application state is visible.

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

### 3.4 Snapshots and Journal Trimming

- When a node is too far behind and the needed range has already been trimmed, it sends `SnapshotRequest` to a peer, which streams the current row set of each table in chunks as `SnapshotBegin -> SnapshotChunk -> SnapshotEnd`; snapshot rows are also merged by cell-level LWW and applied idempotently.
- The leader periodically computes a trim watermark: for each `origin`, it takes the minimum applied sequence across itself and all known nodes, trims journal entries below that watermark, and respects `Journal.RetentionHours` / `Journal.MaxEntries`.
- Trimming happens only on the leader and requires applied vectors from all nodes; unknown nodes never cause journal entries to be dropped by mistake.

### 3.5 Aggregate Tables (TimeFold)

TimeFold tables are registered with the sync layer as `@timefold:<name>`, with bucket keys as row keys. With synchronization enabled:

- Native incremental SQL (`col = col + delta`) becomes "read current value, then write the absolute value" on the capture path, so every change carries a complete absolute value instead of a relative delta;
- Remote application writes that absolute value directly under LWW, so concurrent accumulation across servers is not amplified by duplicate application;
- TimeFold registers its schema automatically on `open`, requiring no changes in business modules.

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
    "Port": 24457,
    "Secret": "",
    "Nodes": [
        { "NodeId": 1, "Address": "127.0.0.1", "Port": 24457 }
    ],
    "Datasets": [
        "settings", "blacklist", "mute", "chat", "market", "statistics", "tpa"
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

| Field | Default | Description |
| --- | --- | --- |
| `Enabled` | `false` | Whether database sync is enabled |
| `NodeId` | `1` | Unique ID of this node; must appear in `Nodes` and be non-zero |
| `BindAddress` / `Port` | `127.0.0.1` / `24457` | Listen address and port of this node |
| `Secret` | empty | Pre-shared key (PSK); at least 32 bytes when enabled and identical on all nodes |
| `Nodes` | `[]` | Static cluster membership; each entry has `NodeId`, `Address`, `Port`; must include this node |
| `Datasets` | seven built-in databases | Names of datasets to synchronize, i.e. database file names without `.db` (`settings` maps to `settings.db`) |
| `PlayerShards` | `64` | Number of player lease shards; `xuid` is hashed into a shard |
| `Tree.MaxDepth` / `Tree.MaxChildren` | `3` / `8` | Maximum depth of the distribution tree and maximum children per node |
| `Election.HeartbeatMs` | `500` | Leader heartbeat interval (milliseconds) |
| `Election.ElectionTimeoutMinMs` / `MaxMs` | `1200` / `2400` | Lower and upper bounds of the election timeout (milliseconds) |
| `Election.LeaseTtlMs` | `3000` | Leader lease and tree broadcast period (milliseconds) |
| `Journal.RetentionHours` / `MaxEntries` | `72` / `200000` | Journal retention in hours and maximum entry count |
| `Transport.FlushIntervalMs` | `50` | Send-queue flush interval (milliseconds) |
| `Transport.BatchBytes` | `262144` | Byte budget of one change batch |
| `Transport.MaxFrameBytes` | `8388608` | Maximum size of one encrypted frame in bytes; larger frames are rejected |

Deployment requirements:

1. All nodes must share the same `Secret` and `Nodes` list, with unique `NodeId` values and listening ports;
2. TCP ports must be reachable between nodes; binding `BindAddress` to an internal address or restricting sources with a firewall is recommended;
3. Keep the same `datasets` list on all nodes; an odd number of voters is recommended;
4. Back up the `data` directory before enabling it for the first time. Existing data on each node is merged by cell-level LWW through journals or snapshots during the first sync, so whole databases are not wiped.

## 6. Code Entry Points and Integration

The sync layer lives in `src/LOICollectionA/data/sync/`; modules need no business-code changes:

- `SyncRuntime::getInstance().configure(config, dataDir)`: validates configuration, opens `data/sync/identity.db`, and registers the `sqlite` source;
- `BlockRepository::open`: when the database file stem matches `Datasets`, it calls `mountDataset` automatically, creates the `_sync_*` system tables in the database, and enables capture;
- `TypedTable::open`: registers the table schema and `TypedTableCore` with the runtime for journal capture, snapshots, and remote application;
- `TimeFold::open`: registers the `@timefold:<name>` table;
- Write paths: single-row writes in `TypedTable`, `TypedTableBatch`, `TimeFold`, and `clearTypedTable` all go through `WriteBatch` capture and produce `_sync_journal` entries;
- `SyncRuntime::start()` / `stop()` / `shutdown()`: driven by the plugin in the `enable`, `disable`, and `unload` stages;
- `SyncSourceRegistry`: registers `SyncSource` implementations by data-source type; `sqlite` is provided today. Future JSON sync only needs to implement the same interface and register a new prefix.

## 7. Secure Transport

- **Handshake**: client and server each send `Hello{version, nodeId, nonce32}`; both derive a session key with `HMAC-SHA256(PSK, "LOI-SYNC" || nonce_n || nonce_m)` and exchange `authTag` values to verify each other's identity. Any failure closes the connection.
- **Encryption and authentication**: each frame after the handshake is `[u32 type][u64 seq][ChaCha20 ciphertext][32B HMAC-SHA256]`, using Encrypt-then-MAC with independent encryption and MAC keys per direction.
- **Anti-replay**: each frame's `seq` must strictly equal the last received sequence + 1; duplicate, out-of-order, or tampered frames (MAC mismatch) are rejected and the connection is closed.
- **Size limits**: frames larger than `Transport.MaxFrameBytes` are rejected; the send queue applies backpressure instead of growing without bound.

## 8. Operations and Troubleshooting

Each dataset with sync enabled creates five internal sync tables (no manual maintenance required):

| Table | Contents |
| --- | --- |
| `_sync_journal` | Locally produced logical change journal (`origin, seq, hlc, payload`) |
| `_sync_cells` | Cell-level LWW versions and tombstones (`table, key, col, wall, logic, node`) |
| `_sync_applied` | Largest contiguous sequence applied from each origin |
| `_sync_schema` | Table schema fingerprints and column descriptors |
| `_sync_state` | Dataset-level sync state (HLC, baseline marker, etc.) |

Key log lines:

- `DatabaseSync node <id> became leader at term <term>`: this node became leader;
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

## 9. Tests

`tests/common/data/sync/SyncStorageTest.cpp` covers the core sync paths:

- `SyncCryptoTest`: standard vectors for SHA-256, HMAC-SHA256, and ChaCha20;
- `SyncProtocolTest`: `ChangeSet` / `SyncMessage` encode-decode round trips, `SecureSession` rejection of tampered frames and replays;
- `SyncStorageTest`: outer transaction merging nested savepoints and discarding on rollback, convergence between two databases and player claiming, absolute-value capture and application for TimeFold.

Build the server target in debug mode as described in the [Testing Guide](./testing.md); the tests run automatically when the server starts:

```bash
xmake f -m debug --target_type=server -y
xmake -y
```
