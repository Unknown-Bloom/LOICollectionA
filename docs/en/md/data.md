# Data Files

## Configuration File

Configuration files are in the `.json` format, and are generally named `config.json`  
Configuration files are usually automatically generated when the server is first started after installation, located in the `plugins/LOICollectionA/config/` directory  
The configuration items in `config.json` are only read once when the server starts. Modifications to the configuration file afterwards will only take effect after restarting the server  
When you upgrade the plugin version, newly added configuration items are automatically merged into the existing configuration file. Existing configuration items and their values are preserved, so there is no need to add them manually

> [!WARNING]
> The names of the configuration items in the configuration file must be in English, digits, or underscores. Please do not use Chinese as configuration item names, otherwise the configuration file may fail to be read properly.  
> Please do not use text editors such as Notepad that do not support the `.json` format, to avoid corrupting the structure of the configuration file.

```json
{
    "version": 90052239, // Example config version; the real value is generated from the plugin version and used for config sync. Modification is not recommended
    "ConsoleLanguage": "system", // Console language, where system follows the system language, zh_CN is Chinese, en_US is English
    "ServerConfig": { // Server configuration
        "Plugins": { // Built-in plugin configuration
            "Blacklist": {
                "ModuleEnabled": false, // Whether to enable the blacklist
                "BroadcastMessage": true // Whether to enable blacklist content broadcast
            },
            "Mute": false,   // Whether to enable mute
            "Cdk": false, // Whether to enable CDK
            "Menu": { // Menu configuration
                "ModuleEnabled": false, // Whether to enable the menu
                "MenuItemId": "minecraft:clock",  // Item ID used to open the menu
                "EntranceKey": "main", // Menu entrance
                "GuiPath": "menu.lcui" // Gui entry file
            },
            "Tpa": { // TPA configuration
                "ModuleEnabled": false, // Whether to enable TPA
                "TargetScoreboard": "money", // Score object used by TPA request targets
                "BlacklistUpload": 10, // Maximum number of blacklisted targets a player can upload
                "RequestRequired": 100, // Score required for a TPA request
                "RequestTimeout": 60, // TPA request timeout (in seconds)
                "RequestUpload": 5 // Maximum number of teleport requests a player can upload
            },
            "Shop": {
                "ModuleEnabled": false, // Whether to enable the shop
                "GuiPath": "shop.lcui"
            },
            "Monitor": { // Message enhancement configuration
                "ModuleEnabled": false, // Whether to enable message enhancement
                "BelowName": {
                    "ModuleEnabled": true, // Whether to enable player name display
                    "RefreshInterval": 20, // Refresh interval, in ticks (20 ticks = 1 second)
                    "RefreshDisplayInterval": 100, // Display refresh interval, in ticks
                    "Pages": [
                        [
                            "{player}" // Content displayed on each line
                        ]
                    ] // Player name display format, supports LOICollectionA API variables
                },
                "ServerToast": {
                    "ModuleEnabled": true, // Whether to enable server toast notifications
                    "Messager": {
                        "join": true, // Whether to enable the player join server notification
                        "leave": true // Whether to enable the player leave server notification
                    }
                },
                "ChangeScore": {
                    "ModuleEnabled": true, // Whether to enable Score change detection
                    "ScoreboardLists": [] // Objects for detecting Score changes (when empty, all Score changes are detected)
                },
                "DisableCommand": {
                    "ModuleEnabled": true, // Whether to enable command disable detection
                    "CommandLists": [] // List of disabled commands
                },
                "DynamicMotd": {
                    "ModuleEnabled": true, // Whether to enable the dynamic server MOTD
                    "RefreshInterval": 200, // Refresh interval, in ticks (20 ticks = 1 second)
                    "Pages": [
                        "'Players: ' + {server_player_online} + '/' + {server_player_max}" // Content displayed on each line, supports LOICollectionA API variables
                    ]
                },
                "Sidebar": {
                    "ModuleEnabled": true, // Whether to enable the sidebar
                    "RefreshInterval": 20, // Refresh interval, in ticks (20 ticks = 1 second)
                    "Titles": [ // Sidebar titles, each line is the title of the corresponding page
                        "'Title'" // Title, supports LOICollectionA API variables
                    ],
                    "Pages": [
                        [
                            "'Content'" // Content displayed on each line, supports LOICollectionA API variables
                        ] // Content of each page
                    ]
                }
            },
            "Pvp": {
                "ModuleEnabled": false, // Whether to enable PVP
                "ExtraListener": {
                    "onActorHurt": true, // Whether to enable the player damage listener
                    "onSplashPotion": true, // Whether to enable the potion effect listener
                    "onProjectileHit": true // Whether to enable the projectile hit listener
                }
            },
            "Wallet": { // Wallet configuration
                "ModuleEnabled": false, // Whether to enable the wallet
                "TargetScoreboard": "money", // Score object used by the wallet
                "ExchangeRate": 0.1, // Wallet exchange rate
                "RedEnvelopeTimeout": 60, // Red envelope timeout (in seconds)
                "WalletHistoryEnabled": true, // Whether to record the fund ledger
                "WalletHistoryRetentionDays": 90, // Ledger retention days; expired records are cleaned up
                "TransferMinAmount": 1, // Minimum transfer amount; below is rejected (0 = unrestricted)
                "TransferDailyLimit": 0, // Daily accumulated transfer cap (incl. fee), 0 = unrestricted
                "TransferConfirmThreshold": 1000, // Large transfer confirmation threshold; requires GUI confirmation when exceeded (0 = none)
                "TransferCooldownSeconds": 0, // Minimum interval between transfers (seconds), 0 = no cooldown
                "WealthTopSize": 50, // Wealth ranking size (count)
                "WealthRefreshMinutes": 10, // Wealth ranking refresh interval (in minutes)
                "WalletBankEnabled": true, // Whether to enable bank savings
                "WalletBankMinDeposit": 10, // Minimum deposit amount; below is rejected
                "WalletBankDailyRate": 0.0005, // Bank daily interest rate (simple interest, accrues per day)
                "WalletInterestTaxRate": 0.1, // Interest tax rate (deducted from interest into the fee pool)
                "WalletInterestFromPool": true, // Pay interest from the fee pool first (scaled down when the pool is insufficient)
                "RedEnvelopeTargetedEnabled": true, // Whether to enable targeted red envelopes
                "RedEnvelopeMaxCount": 100 // Maximum share count of a single red envelope
            },
            "Chat": { // Chat enhancement configuration
                "ModuleEnabled": false, // Whether to enable chat enhancement
                "FormatText": "'<' + {player} + '> ' + ${0}", // Chat message format, where ${0} is the player's chat content, supports LOICollectionA API variables
                "BlacklistUpload": 10 // Maximum number of blacklisted targets to upload
            },
            "Notice": false, // Whether to enable the notice board
            "Market": { // Player market configuration
                "ModuleEnabled": false, // Whether to enable the player market
                "TargetScoreboard": "money", // Score object used by the player market
                "MaximumUpload": 20, // Maximum number of items a player can upload to the market
                "BlacklistUpload": 10, // Maximum number of blacklisted targets a player can upload
                "TradeRequestTimeout": 60, // Player trade request timeout (in seconds)
                "TradeTimeout": 90, // Player trade timeout (in seconds)
                "ProhibitedItems": [], // Items prohibited from being uploaded to the player market
                "StoreEnabled": true, // Whether to enable the player store (shop) feature
                "StoreReviewEnabled": true, // Whether to enable store review functionality
                "StoreMaximumItems": 20, // Maximum number of items a single store can list
                "StoreCreationCost": 0, // Score cost required to create a store (deducted from TargetScoreboard; free when 0)
                "StoreRankExpression": "0.5 * log1p(transactions30) * clamp(ageDays / 30.0, 0.0, 1.0) + 0.3 * log1p(volume30) * clamp(ageDays / 30.0, 0.0, 1.0) + 0.35 * (smooth(approvedAverage, approvedReviews, globalApprovedAverage, 15.0) - 3.0) * log1p(approved180) + 0.5 * max(0.0, 1.0 - max(ageDays, 0.0) / 7.0) - 3.0 * ratio(badReviews30, reviews30)", // Store ranking expression (LCUI); variables: ageDays, transactions30, volume30, approvedReviews, approvedAverage, approved180, badReviews30, reviews30, globalApprovedAverage; helpers: log1p, clamp, min, max, abs, coalesce, ratio, smooth; invalid expressions fall back to the built-in default
                "StoreTransactionWindowDays": 30, // Store transaction data statistics window (in days)
                "StoreRatingWindowDays": 180, // Store review data statistics window (in days)
                "StoreRiskWindowDays": 30, // Store risk data statistics window (in days)
                "StoreRankRefreshMinutes": 60, // Store leaderboard refresh interval (in minutes)
                "StoreQuoteEnabled": true, // Whether to enable quote aggregation (average price, volume and turnover rankings)
                "StoreQuoteRefreshMinutes": 30, // Quote refresh interval (in minutes)
                "StoreTransactionTaxRate": 0.0, // Transaction tax rate (0.0 ~ 1.0, floor(price × rate); can be overridden at runtime via /market tax)
                "StorePriceCeilingRatio": 0.0, // Price ceiling ratio (based on the 30-day average price; listings above average × ratio are rejected, 0 disables)
                "StoreWantedEnabled": true, // Whether to enable wanted orders
                "StoreWantedMaxPerPlayer": 5, // Maximum number of concurrent wanted orders per player
                "StoreWantedExpireDays": 7, // Wanted order expiry (in days; frozen prepayment is refunded on expiry)
                "StorePartialBuyEnabled": true, // Whether to enable partial fulfillment of wanted orders
                "StoreAuctionEnabled": true, // Whether to enable auctions
                "StoreAuctionMinDurationMinutes": 30, // Minimum auction duration (in minutes)
                "StoreAuctionMaxDurationHours": 72, // Maximum auction duration (in hours)
                "StoreAuctionMinBidIncrement": 1.05, // Minimum bid increment ratio (a new bid must exceed current price × ratio)
                "StoreAuctionAntiSnipeSeconds": 0, // Anti-sniping duration (in seconds; late bids extend the auction, 0 disables)
                "StoreRepeatTradeLimit": 3, // Repeat trade count limit per trade pair (excess trades are excluded from average price, anti-farming)
                "StorePriceOutlierRatio": 0.0 // Outlier price filter ratio (trades deviating beyond this multiple of the recent average are excluded, 0 disables)
            },
            "BehaviorEvent": { // Behavior event configuration
                "ModuleEnabled": false, // Whether to enable behavior events
                "OrganizeRetentionHours": 144, // Behavior event data retention (in hours)
                "CleanThresholdEvent": 10000, // Behavior event cleanup threshold
                "CleanDatabaseInterval": 1, // Automatic database cleanup interval (in hours)
                "RefreshIntervalInMinutes": 5, // Behavior event recording interval (in minutes)
                "SingleBacktrackingQuantity": 10000, // Maximum number of events per backtracking run (requests above the limit are rejected; within the limit, blocks are restored and packets are sent in batches grouped by subchunk, yielding a tick between batches)
                "Events": { // Behavior event configuration
                    "onPlayerConnect": { // Player connect event
                        "ModuleEnabled": true, // Whether to enable this event
                        "RecordDatabase": true, // Whether to record to the database
                        "OutputConsole": true // Whether to output to the console
                    },
                    "onPlayerDisconnect": { // Player disconnect event
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerChat": { // Player chat event
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerAddExperience": { // Player gaining experience event
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerAttack": { // Player attack event
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerChangePerm": { // Player permission change event
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerDestroyBlock": { // Player block destroy event
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerPlaceBlock": { // Player block place event
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerDie": { // Player death event
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerPickUpItem": { // Player item pickup event
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerRespawn": { // Player respawn event
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerUseItem": { // Player item use event
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerContainerInteract": { // Player container interaction event
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onBlockExplode": { // Block explosion event
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    }
                }
            },
            "Statistics": {
                "ModuleEnabled": false, // Whether to enable statistics
                "RefreshIntervalInMinutes": 5, // Statistics refresh interval (in minutes)
                "RankingPlayerCount": 100, // Number of players displayed on the leaderboard
                "DatabaseInfo": { // Statistics database information (recorded after each exit)
                    "OnlineTime": true, // Whether to enable online time statistics
                    "Kill": true, // Whether to enable mob kill statistics
                    "Death": true, // Whether to enable death statistics
                    "Place": true, // Whether to enable block place statistics
                    "Destroy": true, // Whether to enable block destroy statistics
                    "Respawn": true, // Whether to enable respawn statistics
                    "Join": true, // Whether to enable join server statistics
                    "Movement": true, // Whether to enable movement and state statistics (distance, jumps, sneak/sprint/fly time)
                    "Combat": true, // Whether to enable combat statistics (player kills, damage, attacks)
                    "Item": true, // Whether to enable item statistics (use, pickup)
                    "Interaction": true, // Whether to enable block interaction statistics
                    "Progress": true // Whether to enable progress statistics (experience, chat, commands)
                }
            },
            "Web": { // Web console configuration
                "ModuleEnabled": false, // Whether to enable the web console (disabled by default; no port or web.db when off)
                "ListenAddress": "127.0.0.1", // Listen address; loopback only by default, 0.0.0.0 exposes plaintext
                "ListenPort": 8130, // Listen port
                "ProcessorThreads": 2, // Coroutine processor threads
                "IoThreads": 2, // Async IO threads
                "MaxConnections": 64, // Maximum connections (HTTP and WebSocket)
                "DispatchTimeoutMs": 3000, // Timeout waiting for the game thread (milliseconds)
                "BindCodeTtlSeconds": 300, // Bind code lifetime (seconds)
                "BindCodeMaxAttempts": 5, // Per-IP bind request capacity per minute and consecutive failure threshold (persistent 15-minute lockout)
                "SessionTtlHours": 72, // Session lifetime (hours)
                "MaxSessionsPerPlayer": 3, // Maximum active sessions per player, oldest evicted first
                "CookieSecure": true, // True behind HTTPS reverse proxy; set false for local HTTP debugging
                "PublicUrl": "", // Public URL; derived from the Host header when empty (CSP and Origin checks)
                "TrustedProxies": [], // Only trust X-Forwarded-For from these addresses
                "AllowTransfer": true, // Allow web transfers
                "AllowMarket": true, // Allow web market purchases
                "AllowChat": true, // Allow web chat
                "AllowBank": true, // Allow web bank operations (player must be online)
                "ChatMaxLength": 256, // Maximum characters per chat message
                "ChatHistorySize": 200 // In-memory chat ring buffer size
            }
        },
        "ProtableTool": { // Portable tool configuration
            "BasicHook": { // Basic feature configuration
                "ModuleEnabled": false, // Whether to enable basic features
                "FakeSeed": "$random" // Fake seed configuration
            },
            "RedStone": 0, // Redstone high-frequency detection, where the value is the frequency per second (disabled when 0)
            "OrderedUI": false // Whether to enable ordered UI
        },
        "DatabaseSync": { // Multi-server database sync configuration
            "Enabled": false, // Whether to enable multi-server database sync
            "NodeId": 1, // Unique ID of this node; for multi-host setups only this changes per server
            "BindAddress": "127.0.0.1", // Listen address of this node (use an internal address, or 0.0.0.0 with firewall rules, for multi-host)
            "Port": 0, // Listen port; 0 derives 24457 + NodeId - 1 automatically
            "Secret": "", // Pre-shared key factor (at least 32 bytes when enabled; identical on all nodes; generate with openssl rand -hex 32)
            "TrustOnFirstUse": true, // Pin peer public key after verified first handshake; false = strict allowlist only
            "HandshakeTimeoutMs": 8000, // Total handshake time budget in ms
            "MaxConcurrentHandshakes": 64, // Maximum concurrent handshakes
            "HandshakeClockSkewMs": 60000, // Maximum handshake timestamp skew in ms
            "MaxHlcSkewMs": 60000, // Maximum remote HLC clock skew in ms (anti clock-poisoning)
            "Nodes": [ // Static cluster member list (identical on all nodes; local entry may be omitted)
                {
                    "NodeId": 1, // Node ID
                    "Address": "127.0.0.1", // Node address
                    "Port": 0, // Node port; 0 derives 24457 + NodeId - 1 automatically
                    "PublicKey": "" // Optional: peer Ed25519 public key (64 hex chars) for strict pinning
                }
            ],
            "Datasets": [ // Datasets to synchronize (built-in SQLite as data:<db name>; json:cdk etc. may also be added explicitly)
                "data:settings",
                "data:blacklist",
                "data:mute",
                "data:chat",
                "data:market",
                "data:statistics",
                "data:tpa"
            ],
            "Tree": { // Hierarchical tree distribution configuration
                "MaxDepth": 3, // Maximum depth of the distribution tree
                "MaxChildren": 8 // Maximum children per node
            },
            "Election": { // Leader election configuration
                "HeartbeatMs": 500, // Leader heartbeat interval (in milliseconds)
                "ElectionTimeoutMinMs": 1200, // Minimum election timeout (in milliseconds)
                "ElectionTimeoutMaxMs": 2400, // Maximum election timeout (in milliseconds)
                "LeaseTtlMs": 3000 // Leader lease timeout (ms; steps down without quorum heartbeat acks)
            },
            "Journal": { // Change journal configuration
                "RetentionHours": 72, // Journal retention (in hours)
                "MaxEntries": 200000, // Maximum journal entries per dataset
                "OfflineGraceMinutes": 30 // Grace period in minutes before offline nodes stop blocking trimming (0 means offline nodes always block trimming)
            },
            "Transport": { // Transport configuration
                "BatchBytes": 262144, // Byte budget of one change batch
                "MaxFrameBytes": 8388608, // Maximum size of one encrypted frame in bytes
                "BatchWindowMs": 2, // Maximum local batch sealing wait (ms)
                "MaxBatchLeaves": 128, // Maximum leaves per OriginBatch
                "PackBytes": 1048576, // Maximum plaintext size of one Pack
                "IoThreads": 2, // asio I/O thread count
                "WorkerThreads": 4, // Verification/apply worker thread count
                "QueueBytes": 4194304, // Per-connection send queue limit
                "FrameDeadlineMs": 5000, // Absolute per-frame read deadline (ms)
                "WriteStallMs": 5000, // Write-stall disconnect threshold (ms)
                "DurableWrites": true // Retained field (SQLite durability configured by the connection pool)
            },
            "Spine": { // Static spine configuration
                "Fanout": 5, // Static tree fan-out
                "MaxHops": 12, // Routed/flood TTL limit
                "FloodDedupEntries": 4096 // Flood dedup LRU capacity
            },
            "Repair": { // Snapshot and digest repair configuration
                "DigestIntervalSeconds": 300, // Digest exchange period (seconds, 0 disables)
                "SnapshotPageBytes": 262144, // Snapshot page target size
                "SnapshotStageBytes": 67108864, // Per-snapshot staging limit
                "SnapshotResumeWindowMs": 600000, // Staging retention window (ms)
                "MaxInboundSnapshots": 2, // Concurrent inbound snapshots
                "MaxInboundSnapshotBytesPerSecond": 0, // Per-node inbound snapshot rate limit (bytes/s, 0 unlimited)
                "InstallSnapshot": true // Whether per-origin atomic snapshot install is enabled
            },
            "PlayerFence": { // Player write fence configuration
                "Mode": "Off", // Off / BestEffort / Quorum
                "TimeoutMs": 1500, // Acquire and catch-up timeout (ms)
                "BatchWindowMs": 10 // Retained field (fence requests are currently sent immediately)
            },
            "Diagnostics": { // Diagnostics logging configuration
                "IntervalSeconds": 60, // Periodic diagnostics log interval (in seconds)
                "AlertThrottleSeconds": 300, // Minimum throttle between failure/lag alerts (in seconds)
                "LagWarnMs": 5000, // Apply lag alert threshold (in milliseconds)
                "Format": "Text" // Periodic diagnostic format: Text or Json
            },
            "Policies": [] // Optional table policy declarations: Dataset / Table / Policy (Lww, SingleWriter, KeyOwner, LocalOnly)
        }
    },
    "ClientConfig": { // Client configuration (only takes effect for client targets)
        "Music": { // Client "NetEase Cloud Music playback notification" module configuration
            "ModuleEnabled": true, // Whether to enable this module
            "SourceAppFilters": [ // Media source whitelist; matches a substring of SourceAppUserModelId; leave empty to allow any source
                "cloudmusic",
                "netease"
            ],
            "IgnorePaused": true, // Whether to also show when paused (true means do not show)
            "HoldDuration": 8.0, // Hold duration (in seconds)
            "CardMaxWidth": 420.0, // Card maximum width (pixels)
            "CardMinWidth": 300.0, // Card minimum width (pixels)
            "CardPadding": 12.0, // Card padding (pixels)
            "TitleFontSize": 24.0, // Title font size
            "ArtistFontSize": 16.0, // Artist font size
            "AlbumFontSize": 14.0, // Album font size
            "LineSpacing": 8.0, // Line spacing between lines (pixels)
            "CoverSize": 64.0, // Cover side length inside the card (pixels); set to 0 to disable the cover
            "SlideDistance": 48.0, // Horizontal offset for slide-in / slide-out (pixels)
            "VisualizerHeight": 22.0, // Audio visualizer height (pixels); set to 0 to disable and skip audio capture
            "VisualizerBarGap": 2.0, // Visualizer bar gap (pixels)
            "EnterDuration": 0.5, // Slide-in animation duration (in seconds)
            "ExitDuration": 0.4 // Slide-out animation duration (in seconds)
        },
        "LoadingScreen": { // Client loading screen module configuration
            "ModuleEnabled": true, // Whether to enable this module
            "RouteKeywords": [ // Loading screen route keywords; any match counts as loading
                "loading",
                "preloading"
            ],
            "Title": "LOADING", // Loading screen title
            "Tips": [ // Tip texts shown in rotation
                "Loading terrain..."
            ],
            "CubeSize": 19.0, // Cube edge length (pixels)
            "BarWidth": 440.0 // Progress bar width (pixels)
        }
    },
    "ScriptPermission": { // LCUI sandbox permissions
        "PermissionFilePath": "gui/permission.json" // Permission file location
    },
    "LanguageServer": { // LCUI language server
        "enabled": false, // Whether to enable
        "port": 9257 // Local port
    }
}
```

> [!NOTE]
> The above content is taken from the configuration file structure of LOICollectionA 1.19.0. The configuration file structure of later versions may differ.

## Module Data Files

Data files refer to files that store data in the database. Data files are the core of the database, as they store all the data in the database. Data files can be text files, binary files, or other types of files. The format and content of a data file depend on the type of database and the application scenario.  
Since 1.17.0 module data is stored through exactly two carriers:

| Carrier | Shape | Editable by hand |
| --- | --- | --- |
| Block-storage database | `plugins/LOICollectionA/data/*.db` (SQLite file with block-model tables) | Not recommended — the layout is fixed at compile time and manual edits break the `SchemaMismatch` check |
| JSON file | `notice.json`, `cdk.json`, etc. | Yes, via the in-game editors or by editing the file |

### Database File Overview

| File | Owning module |
| --- | --- |
| `settings.db` | global settings plus the shared tables of Wallet / Language / PvP / Chat / Tpa / Market / Statistics / Notice |
| `blacklist.db` | Blacklist (banned words, ban list) |
| `mute.db` | Mute (mute list) |
| `chat.db` | Chat (chat logs, interception rules) |
| `market.db` | Market (market, store, wanted, auction, quotes) |
| `statistics.db` | Statistics (player statistics) |
| `tpa.db` | Tpa (teleport requests) |
| `behaviorevent.db` | BehaviorEvent (behavior event logs; restoration data is stored as binary NBT) |
| `sync/identity.db` | local identity map (`uuid <-> xuid` and player names; local only, never synchronized) |
| `sync/json_sync.db` | slot state, change journal, and watermarks for JSON datasets (`json:*`); created automatically when JSON sync is enabled |

> [!WARNING]
> 1.17.0 moves the data layer to block storage, and the plugin does **not** replay old data at start-up. To keep it, run `scripts/migrate/migrate_block.py` by hand; back up `plugins/LOICollectionA/data` first and follow [Data Migration](../course/migrate.md) for the full procedure.

> [!TIP]
> In most cases, you do not need to modify data files manually, because most data files have built-in editors during the use of `LOICollectionA`. Starting from 1.15.0, Menu and Shop have been changed to edit lcui data files directly, and in-game editors are no longer provided.

### Database Sync Across Servers (DatabaseSync)

Since 1.19.0, multiple server instances can form a cluster through `ServerConfig.DatabaseSync` so that SQLite datasets and `JsonStorage` JSON datasets converge automatically across nodes. The feature is disabled by default and synchronizes only the datasets listed in `Datasets`; `behaviorevent` is excluded. Supported JSON datasets are `json:cdk` (CDK codes), `json:notice` (notice content), `json:script` (script `storage`), and `json:playerdata` (script `playerdata`), and **must be added to `Datasets` explicitly** (absent from the default seven databases).

| Field | Default | Description |
| ---- | ---- | ---- |
| `Enabled` | `false` | Whether database sync is enabled |
| `NodeId` | `1` | Unique ID of this node; must appear in `Nodes` and be non-zero |
| `BindAddress` / `Port` | `127.0.0.1` / `0` | Listen address and port of this node; loopback by default, so multi-host deployments must set an internal address or `0.0.0.0` with source restrictions; `Port: 0` derives `24457 + NodeId - 1` |
| `Secret` | empty | Pre-shared key factor; at least 32 bytes when enabled and it must pass an entropy check (at least 10 distinct characters and Shannon entropy >= 3.5, otherwise startup is refused); identical on all nodes |
| `TrustOnFirstUse` | `true` | Pin peer key after strict first-use verification (TOFU); `false` for strict public-key allowlist |
| `HandshakeTimeoutMs` / `MaxConcurrentHandshakes` | `8000` / `64` | Total handshake budget and concurrent handshake limit (64 KiB handshake frame cap against Slowloris/memory amplification) |
| `HandshakeClockSkewMs` / `MaxHlcSkewMs` | `60000` / `60000` | Handshake timestamp window and remote HLC clock-poisoning guard in ms |
| `Nodes` | `[]` | Static cluster member list (`NodeId`, `Address`, `Port`, optional `PublicKey` 64 hex Ed25519 key); missing or `0` `Port` derives `24457 + NodeId - 1`, and a missing local entry is appended automatically |
| `Datasets` | eight built-in databases | Dataset names to synchronize: built-in SQLite as `data:<db name>` (e.g. `data:settings`, legacy bare names normalized automatically) or `json:cdk` / `json:notice` / `json:script` / `json:playerdata`; keep them consistent across nodes |
| `Tree.MaxDepth` / `MaxChildren` | `3` / `8` | Retained fields validated as positive; topology is driven by `Spine.Fanout` |
| `Election.HeartbeatMs` / `ElectionTimeoutMinMs` / `MaxMs` | `500` / `1200` / `2400` | Leader heartbeat interval and randomized election timeout bounds (ms); full Raft-style election uses PreVote, persisted `term`/`votedFor`, and signed vote proofs |
| `Election.LeaseTtlMs` | `3000` | Leader lease timeout (ms): if quorum heartbeat acks are not confirmed within this window, the leader steps down |
| `Journal.RetentionHours` / `MaxEntries` / `OfflineGraceMinutes` | `72` / `200000` / `30` | Journal retention in hours, maximum entries per dataset (forced trim keeps newest), and offline grace minutes before offline nodes stop blocking trimming (0 blocks forever) |
| `Transport.BatchBytes` / `MaxFrameBytes` | `262144` / `8388608` | Per-`OriginBatch` byte budget and maximum encrypted frame size |
| `Transport.BatchWindowMs` / `MaxBatchLeaves` / `PackBytes` | `2` / `128` / `1048576` | Maximum local batch sealing wait (ms), maximum leaves per batch (hard cap 128), maximum plaintext bytes per `Pack` (<= `MaxFrameBytes - 256`) |
| `Transport.IoThreads` / `WorkerThreads` / `QueueBytes` | `2` / `4` / `4194304` | asio I/O threads, verification/apply worker threads, and per-connection send queue limit (plus 256 KiB control reserve) |
| `Transport.FrameDeadlineMs` / `WriteStallMs` / `DurableWrites` | `5000` / `5000` / `true` | Absolute per-frame read deadline and write-stall disconnect threshold (ms); `DurableWrites` is mapped but retained, SQLite durability is configured by the connection pool |
| `Spine.Fanout` / `MaxHops` / `FloodDedupEntries` | `5` / `12` / `4096` | Static spine fan-out, routed/flood TTL limit, and flood dedup LRU capacity |
| `Repair.DigestIntervalSeconds` | `300` | Digest exchange and divergence repair period (seconds, 0 disables) |
| `Repair.SnapshotPageBytes` / `SnapshotStageBytes` | `262144` / `67108864` | Snapshot page target size and per-snapshot staging/materialization limit |
| `Repair.SnapshotResumeWindowMs` / `MaxInboundSnapshots` | `600000` / `2` | Snapshot staging resume window (ms) and concurrent inbound snapshot limit |
| `Repair.MaxInboundSnapshotBytesPerSecond` / `InstallSnapshot` | `0` / `true` | Per-node inbound snapshot rate limit (bytes/s, 0 unlimited; oversized pages wait for a full 1-second token bucket) and whether per-origin atomic snapshot install is allowed |
| `PlayerFence.Mode` / `TimeoutMs` / `BatchWindowMs` | `"Off"` / `1500` / `10` | Player write fence mode (`Off` / `BestEffort` / `Quorum`) and acquire/catch-up timeout (ms); `BatchWindowMs` is retained, and when enabled canonical player writes are checked by capture |
| `Diagnostics.IntervalSeconds` / `AlertThrottleSeconds` / `LagWarnMs` / `Format` | `60` / `300` / `5000` / `"Text"` | Periodic diagnostics interval (s), failure/lag alert throttle (s, 0 disables), apply-lag alert threshold (ms), and output format (`Text` or `Json`) |
| `Policies` | `[]` | Table policy declaration array; each entry has `Dataset`, `Table`, and `Policy` (`Lww` / `SingleWriter` / `KeyOwner` / `LocalOnly`) |

Enabling steps:

1. Assign a unique `NodeId` to each server and list all members in `Nodes` on every server (the local entry may be omitted); configs may stay identical apart from `NodeId` and `BindAddress` (set to the host's internal address), with `Port` left at `0` to derive `24457 + NodeId - 1` automatically;
2. Set the same high-entropy `Secret` of at least 32 bytes on all servers (recommended: `openssl rand -hex 32`) and open the TCP listening ports between nodes (restrict source IPs to cluster peers in your firewall). Transport encryption uses libsodium (mutual Ed25519 signatures + ephemeral X25519 ECDHE forward secrecy + XChaCha20-Poly1305 AEAD): each server auto-generates `data/sync/node_identity.key` on first start and logs `DatabaseSync node Ed25519 public key`. By default `TrustOnFirstUse` pins each peer's key into `data/sync/trusted_nodes.json` after its first fully verified handshake (you can also pre-fill `Nodes.PublicKey` to enforce pinning from the start). Legacy PSK-only handshakes are no longer accepted; upgrade all cluster nodes together. Changes propagate as signed/Merkle-rooted `OriginBatch`es inside encrypted `Pack`s, verified against the pinned key of `origin`; when journal gaps are too large, a paged snapshot is requested directly from the node owning the missing origin, and the receiver validates the signed `SnapshotManifest`, page hashes, and Merkle root before installing per-origin state atomically and advancing the watermark, so malicious nodes cannot forge other origins' data or tamper with sync watermarks;
3. Set `Enabled` to `true` and restart the servers; an odd number of voting nodes is recommended, and each node persists `term`/`votedFor` in `election_state` after first start;
4. Back up the `data` directory before enabling it for the first time. Existing data on each node is merged by cell-level LWW during the first sync, and per-origin snapshots replace only that origin's cells, so whole databases are not deleted.

Each synchronized SQLite database gains six internal tables: `_sync_journal`, `_sync_cells`, `_sync_applied`, `_sync_schema`, `_sync_state`, and `_sync_compaction`. JSON sync state is stored separately in `data/sync/json_sync.db` without changing the layout of the original JSON files. `data/sync/identity.db` stores each server's own `uuid <-> xuid` mapping and is never synchronized.

Key points for JSON sync and player identity:

- CDK gains an optional parallel array `player_xuid` recording the redeemer's xuid. Deduplication checks both `player` (uuid) and `player_xuid` (xuid), so legacy entries without `player_xuid` keep working. Concurrent redemptions of the same non-personal CDK on two servers merge as a set union on both sides.
- `playerdata` syncs under the logical key `x-<xuid>` when `xuid` is known (the local folder stays `player-<uuid>` and is never renamed). If this node does not know the local `uuid` for that `xuid` yet, data is staged in `json_sync.db` and merged into `player-<uuid>` automatically when the player joins. Players without a recorded `xuid` sync under the local fallback key `l-<nodeId>-<uuid>` and migrate to `x-<xuid>` once an `xuid` is recorded.

See [Database Sync Across Servers](../dev/sync.md) for details on the design, identity rules, and troubleshooting.

### permission.json (gui directory)

`permission.json` is the script capability authorization file, located in the `plugins/LOICollectionA/gui/` directory. It controls the sensitive capabilities each script may invoke: command execution (`mc::runCmd`), business reads/writes (`GUIManager::value/request/callback`), and cross-script navigation (`GUIManager::open`).

Authorization runs in two gates: first the script's **trust level** is checked for the required **capability** (coarse gate), then the per-script id allowlist is matched exactly (fine gate). Both must pass.

> [!IMPORTANT]
> Authorization uses a deny-by-default policy (`defaultPolicy: "deny"`). Scripts and authorization are separate: after editing a script (especially `menu.lcui` / `shop.lcui`) to add new capability calls, you must sync `permission.json` accordingly, otherwise those calls are denied and an error is logged.

| Field | Type | Description |
| ---- | ---- | ---- |
| `defaultPolicy` | string | Default policy for scripts not listed in `scripts`: `"deny"` or `"allow"`. Keep `"deny"` |
| `scripts.<id>` | object | Authorization entry for a script, where `<id>` is the short script id (e.g. `wallet`, `market.auction`, `menu`) |
| `scripts.<id>.enabled` | boolean | Whether opening this script is allowed |
| `scripts.<id>.commands.allow` | boolean | Whether `mc::runCmd` is allowed |
| `scripts.<id>.commands.templates` | string[] | Command allowlist (exact match). When empty, commands are denied even if `allow` is `true` |
| `scripts.<id>.gui.values` | string[] | Allowlist of `GUIManager::value` ids |
| `scripts.<id>.gui.requests` | string[] | Allowlist of `GUIManager::request` ids |
| `scripts.<id>.gui.callbacks` | string[] | Allowlist of `GUIManager::callback` ids |
| `scripts.<id>.gui.navigations` | string[] | Allowlist of target script ids or form ids this script may navigate to via `GUIManager::open`. When empty, only its own forms may be opened |
| `defaultTrust` | string | Trust level used by scripts that do not declare `trust`; defaults to `"user"`. Must be a key defined in `trustLevels` |
| `trustLevels` | object | Map of trust level → capability-name array, e.g. `{"user": ["GuiRead","GuiWrite"], "builtin": ["GuiRead","GuiWrite","ServerCommand"]}` |
| `scripts.<id>.trust` | string | Trust level of this script; falls back to `defaultTrust` when omitted. Determines the capability set it holds |
| `budget` | object | Global execution-budget override accepting `maxInstructions`, `maxWallTimeMs`, `maxFrames`, and related keys; omitted fields keep the built-in defaults |
| `scripts.<id>.budget` | object | Execution-budget override for this script; omitted fields inherit the root `budget`. See [Execution Budget and Call Depth](./lcui.md#execution-budget-and-call-depth) for keys and ranges |

Each sensitive call requires a capability up front; missing it is denied even if the id allowlist matches:

| Call | Required capability |
| ---- | ---- |
| `GUIManager::value` / `GUIManager::request` | `GuiRead` |
| `GUIManager::callback` | `GuiWrite` |
| `GUIManager::open` / `GUIManager::switchTo` (incl. cross-script) | `GuiWrite` |
| `mc::runCmd` | `ServerCommand` |
| Read script storage / player data | `StorageRead` / `PlayerDataRead` |
| Write script storage / player data | `StorageWrite` / `PlayerDataWrite` |

```json
{
    "defaultPolicy": "deny",
    "defaultTrust": "user",
    "trustLevels": {
        "builtin": ["GuiRead", "GuiWrite", "ServerCommand", "PlayerDataRead", "PlayerDataWrite", "StorageRead", "StorageWrite"],
        "admin":   ["GuiRead", "GuiWrite", "ServerCommand", "PlayerDataRead", "PlayerDataWrite", "StorageRead", "StorageWrite"],
        "user":    ["GuiRead", "GuiWrite"]
    },
    "scripts": {
        "menu": {
            "enabled": true,
            "trust": "builtin",
            "commands": {
                "allow": true,
                "templates": ["say No permission", "say No score"]
            },
            "gui": {
                "values": [],
                "requests": [],
                "callbacks": [],
                "navigations": []
            }
        },
        "wallet": {
            "enabled": true,
            "commands": { "allow": false, "templates": [] },
            "gui": {
                "values": ["wallet.history", "wallet.players.offline", "wallet.players.online", "wallet.rank"],
                "requests": ["wallet.bank.deposit", "wallet.bank.info", "wallet.bank.withdraw", "wallet.info", "wallet.rank.self", "wallet.redenvelope.submit", "wallet.transfer.info", "wallet.transfer.submit"],
                "callbacks": ["wallet.transfer.confirm", "wallet.wealth"],
                "navigations": []
            }
        }
    }
}
```

> [!NOTE]
> `navigations` only constrains **cross-script** navigation. A script opening one of its own forms (`GUIManager::open("wallet", ...)` inside `wallet`) needs no grant. The target script must also be listed in `scripts` with `enabled` set to `true`.

> [!TIP]
> Authorization for built-in scripts (`blacklist`, `wallet`, etc.) is maintained automatically with plugin updates. `menu` / `shop` are scripts you write yourself, so their authorization must be synced manually based on the commands and GUI ids actually invoked in the script.

### Script Storage (storage / playerdata) {#script-storage}

`storage` and `playerdata` are the script-facing persistence namespaces, backed by `JsonStorage`. Their APIs are identical; only the scope differs: `storage` is isolated per script, while `playerdata` is additionally isolated per player.

```lcui
storage::set("enabled", true);
let enabled: optional<bool> = storage::get("enabled");

playerdata::set("points", playerdata::get("points") ?? 0);
if (playerdata::has("points")) [
    print(playerdata::keys());
]
```

| Function | Returns | Description |
| --- | --- | --- |
| `get(key)` | any value or `None` | `None` when the key is missing |
| `set(key, value)` | the stored value | Accepts `int` / `float` / `string` / `bool` / plain objects / arrays |
| `has(key)` | `bool` | Whether the key exists |
| `remove(key)` | `bool` | Removes the key and reports whether it existed |
| `keys()` | `string[]` | All keys in insertion order |
| `clear()` | `None` | Clears the current scope |

Scope and on-disk paths:

| Namespace | Scope | Path (relative to `plugins/LOICollectionA/data/`) |
| --- | --- | --- |
| `storage` | current script | `script/storage/script-<script id>.json` |
| `playerdata` | current player + current script | `script/playerdata/player-<player id>/script-<script id>.json` |

Bytes outside `[A-Za-z0-9_-]` in script and player ids are percent-encoded to prevent path traversal. `storage` requires a script context; `playerdata` also requires a player context. Missing contexts fail the call instead of falling back to global storage.

When `json:script` / `json:playerdata` are listed in `DatabaseSync.Datasets`, the corresponding files participate in multi-server synchronization automatically (otherwise they remain purely local). `playerdata` uses `xuid` as an optional second identity: `x-<xuid>` logical keys when available, a local `uuid` fallback key otherwise, while the on-disk directory always stays `player-<uuid>`.

Capabilities and limits:

- `get` / `has` / `keys` require `StorageRead` or `PlayerDataRead`; `set` / `remove` / `clear` require `StorageWrite` or `PlayerDataWrite`
- Keys are capped at 512 bytes; a single serialized value at 1 MiB; a file at 16 MiB (larger files are refused on load)
- Object / array nesting is capped at 64; non-finite floats, native objects, functions and enum values cannot be stored
- Each value file is loaded on first access and cached in memory; `set` / `remove` / `clear` write back to disk immediately
- Bulk writes save the whole file each time; prefer pre-seeding a JSON file outside the script for large initial data

### menu.lcui (config directory)

> Starting from LOICollectionA 1.15.0, Menu no longer reads `menu.json`. Please create `menu.lcui` yourself in the `plugins/LOICollectionA/config` directory, directly define `MenuData` in the file, and open it using `MenuForm`. The form ID corresponds to the Id passed in `/menu gui <Id>`.

> [!IMPORTANT]
> Every script variable must be declared with `let` (`const` only declares associated constants inside `impl` / `trait` bodies); a bare assignment no longer creates a variable. Keep the `let` when copying the examples below, otherwise loading the script reports `Variable 'x' is not declared` and the script is not enabled. See [lcui syntax](./lcui.md) and [Data Migration](../course/migrate.md).

```lcui
let button1 = new MenuItemData();
button1.type = "button";
button1.title = "Button 1";
button1.id = "Button1";
button1.run = [ "say Button1" ];
button1.permission = 0;

let form = new MenuForm("main", "Menu Example");
form.label("This is a menu example", new TextOptions());
form.button("Button 1", button1, func () -> void {
}, new ButtonOptions());
form.closeButton();
form.show(func (result) -> void {
    if (result.closeReason == 2) [
        mc::runCmd("say No permission");
    :
        if (result.closeReason == 3) [
            mc::runCmd("say No score");
        ]
    ]
});

let confirmAction = new MenuItemData();
confirmAction.type = "button";
confirmAction.title = "Confirm";
confirmAction.run = [ "say Confirm" ];
confirmAction.permission = 0;

let cancelAction = new MenuItemData();
cancelAction.type = "button";
cancelAction.title = "Cancel";
cancelAction.run = [ "say Cancel" ];
cancelAction.permission = 0;

let box = new MenuMessageBox("Menu1", "Menu 1");
box.body("This is a menu 1");
box.button1("Confirm", confirmAction);
box.button2("Cancel", cancelAction);
box.show(func (result) -> void {
});

```

### shop.lcui (config directory)

> Starting from LOICollectionA 1.15.0, Shop no longer reads `shop.json`. Please create `shop.lcui` yourself in the `plugins/LOICollectionA/config` directory, directly define `ShopData` in the file, and open it using `ShopForm`. The form ID corresponds to the Id passed in `/shop gui <Id>`.

```lcui
let mainBuy = new ShopData();
mainBuy.id = "MainBuy";
mainBuy.type = "buy";
mainBuy.title = "Buy Shop Example";
mainBuy.content = "This is a shop example";
mainBuy.exitCommand = "say Exit Shop";
mainBuy.scoreCommand = "say No score";

let apple = new ShopItemData();
apple.type = "commodity";
apple.title = "Apple";
apple.introduce = "A red apple";
apple.number = "Buy number";
apple.id = "minecraft:apple";
let appleScore = new ScoreRequirement();
appleScore.objective = "money";
appleScore.value = 100;
apple.scores = [ appleScore ];

mainBuy.items = [ apple ];

let form = new ShopForm("MainBuy", mainBuy);
form.show(func (result) -> void {
    if (result.closeReason == 1) [
        if (result.resultCode == 1) [
            mc::runCmd(result.shop.scoreCommand);
        ]
    ]
});

```

> [!TIP]
> Apart from Menu and Shop, the interface files of the other modules (Blacklist, Mute, Cdk, Chat, Market, Notice, Pvp, Statistics, Tpa, Wallet, Language, etc.) are bundled with the plugin in the `plugins/LOICollectionA/gui` directory (e.g. `blacklist.lcui`, `mute.lcui`). They are updated together with the plugin and are not editable configuration files. Please do not modify them directly. (If you need to modify them, study the lcui syntax in depth first)

### notice.json

> [!NOTE]
> The following content is taken from the `notice.json` structure of LOICollectionA 1.10.0. The `notice.json` structure of later versions may differ.  
> You can find the `notice.json` file in the `plugins/LOICollectionA/config` directory.  

For the built-in editor, you can edit it through the following [command](./command.md#notice)

```json
{
    "main": { // Notice ID (must be unique)
        "title": "'Test Notice 123'", // Notice title
        "content": [ // Notice content (supports multiple lines)
            "'This is a test text 1'", // Content of line 1
            "'This is a test text 2'", // Content of line 2
            "'This is a test text 3'" // Content of line 3
        ],
        "priority": 0, // Notice priority
        "poiontout": true // Whether the notice pops up when a player comes online
    }
}
```

### cdk.json

> [!NOTE]
> The following content is taken from the `cdk.json` structure of LOICollectionA 1.7.0. The `cdk.json` structure of later versions may differ.  
> You can find the `cdk.json` file in the `plugins/LOICollectionA/config` directory.  

For the built-in editor, you can edit it through the following [command](./command.md#cdk)

```json
{
    "cdk": { // CDK ID (must be unique)
        "personal": false, // Whether it can only be redeemed once
        "player": [], // List of players who redeemed the CDK
        "scores": { // Scores granted by the CDK (optional)
            "money": 100 // Score amount granted by the CDK
        },
        "item": [ // Items granted by the CDK (optional)
            { 
                "id": "minecraft:apple", // Item ID
                "name": "apple", // Item name
                "quantity": 1, // Item quantity
                "specialvalue": 0, // Item special value
                "type": "universal" // Item parsing type
            },
            {
                "id": "{Count:2b,Damage:0s,Name:'minecraft:apple',WasPickedUp:0b}",
                "type": "nbt"
            }
        ],
        "title": { // Title granted by the CDK (optional)
            "None": 0 // Title ID (a value of 0 means a permanent title)
        },
        "time": "0" // CDK deletion time (the exact format is %Y%m%d%H%M%S; when 0, it exists permanently)
    }
}
```

> [!DANGER]
> When the server is starting, please do not modify data files directly, otherwise data content is very likely to be lost.

---

> [!TIP]
> Sometimes, friends are really great ヾ(•ω•`)o
