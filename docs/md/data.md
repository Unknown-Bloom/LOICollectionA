# 数据文件

## 配置文件

配置文件属于 `.json` 格式的文件，一般情况下文件名为 `config.json`  
配置文件通常是在安装完成后 `第一次启动服务器` 时自动生成，位于 `plugins/LOICollectionA/config/` 目录下  
对于 `config.json` 中的配置项，在 `启动服务器` 时只会进行一次读取，之后对配置文件的修改需要 `重启服务器` 才会生效  
当您升级插件版本时，新增的配置项会自动合并进现有配置文件，已有配置项及其取值会被保留，无需手动补写

> [!WARNING]
> 配置文件中的配置项，必须为 `英文` 或 `数字` 或 `下划线`，请不要使用中文作为配置项的名称，否则会导致配置文件无法正常读取。  
> 请勿使用记事本等不支持 `.json` 格式的文本编辑器进行编辑，以免导致配置文件结构损坏。

```json
{
    "version": 90052239, // 配置文件版本号示例值，实际由插件版本号自动生成，用于配置同步，不建议修改
    "ConsoleLanguage": "system", // 控制台语言，其中 system 为跟随系统语言，zh_CN 为中文，en_US 为英文
    "ServerConfig": { // 服务端配置
        "Plugins": { // 内置插件配置
            "Blacklist": {
                "ModuleEnabled": false, // 是否启用黑名单
                "BroadcastMessage": true // 是否启用黑名单内容广播
            },
            "Mute": false,   // 是否启用禁言
            "Cdk": false, // 是否启用 CDK
            "Menu": { // 菜单配置
                "ModuleEnabled": false, // 是否启用菜单
                "MenuItemId": "minecraft:clock",  // 打开菜单物品 ID
                "EntranceKey": "main", // 菜单入口
                "GuiPath": "menu.lcui" // Gui 入口文件
            },
            "Tpa": { // TPA 配置
                "ModuleEnabled": false, // 是否启用 TPA
                "TargetScoreboard": "money", // TPA 请求目标使用 Score 对象
                "BlacklistUpload": 10, // 玩家黑名单目标最大上传数量
                "RequestRequired": 100, // TPA 请求所需 Score 数量
                "RequestTimeout": 60, // TPA 请求超时时间（单位为秒）
                "RequestUpload": 5 // 玩家传送请求最大上传数量
            },
            "Shop": {
                "ModuleEnabled": false, // 是否启用商店
                "GuiPath": "shop.lcui"
            },
            "Monitor": { // 消息强化配置
                "ModuleEnabled": false, // 是否启用消息强化
                "BelowName": {
                    "ModuleEnabled": true, // 是否启用玩家名称显示
                    "RefreshInterval": 20, // 刷新间隔，单位为 tick（20 tick = 1 秒）
                    "RefreshDisplayInterval": 100, // 刷新显示间隔，单位为 tick
                    "Pages": [
                        [
                            "{player}" // 每行显示内容
                        ]
                    ] // 玩家名称显示格式，支持 LOICollectionA API 变量
                },
                "ServerToast": {
                    "ModuleEnabled": true, // 是否启用服务器提示
                    "Messager": {
                        "join": true, // 是否启用玩家加入服务器提示
                        "leave": true // 是否启用玩家退出服务器提示
                    }
                },
                "ChangeScore": {
                    "ModuleEnabled": true, // 是否启用 Score 变化检测
                    "ScoreboardLists": [] // 检测 Score 变化的对象（为空时会检测所有 Score 的变更）
                },
                "DisableCommand": {
                    "ModuleEnabled": true, // 是否启用指令禁用检测
                    "CommandLists": [] // 被禁用的指令列表
                },
                "DynamicMotd": {
                    "ModuleEnabled": true, // 是否启用动态服务器 MOTD
                    "RefreshInterval": 200, // 刷新间隔，单位为 tick（20 tick = 1 秒）
                    "Pages": [
                        "'Players: ' + {server_player_online} + '/' + {server_player_max}" // 每行显示内容，支持 LOICollectionA API 变量
                    ]
                },
                "Sidebar": {
                    "ModuleEnabled": true, // 是否启用侧边栏
                    "RefreshInterval": 20, // 刷新间隔，单位为 tick（20 tick = 1 秒）
                    "Titles": [ // 侧边栏标题，每一行是对应一页的标题
                        "'Title'" // 标题，支持 LOICollectionA API 变量
                    ],
                    "Pages": [
                        [
                            "'Content'" // 每行显示内容，支持 LOICollectionA API 变量
                        ] // 每页内容
                    ]
                }
            },
            "Pvp": {
                "ModuleEnabled": false, // 是否启用 PVP
                "ExtraListener": {
                    "onActorHurt": true, // 是否启用玩家伤害侦听器
                    "onSplashPotion": true, // 是否启用药水效果侦听器
                    "onProjectileHit": true // 是否启用射击侦听器
                }
            },
            "Wallet": { // 钱包配置
                "ModuleEnabled": false, // 是否启用钱包
                "TargetScoreboard": "money", // 钱包指定使用 Score 对象
                "ExchangeRate": 0.1, // 钱包汇率
                "RedEnvelopeTimeout": 60, // 红包超时时间（单位为秒）
                "WalletHistoryEnabled": true, // 是否记录资金台账
                "WalletHistoryRetentionDays": 90, // 台账保留天数，超期自动清理
                "TransferMinAmount": 1, // 最低转账额，低于该值拒绝（0 = 不限）
                "TransferDailyLimit": 0, // 单日累计转账上限（含手续费），0 = 不限
                "TransferConfirmThreshold": 1000, // 大额转账确认阈值，超过需 GUI 二次确认（0 = 不需确认）
                "TransferCooldownSeconds": 0, // 两次转账最小间隔（秒），0 = 无冷却
                "WealthTopSize": 50, // 财富排行榜容量（单位为个）
                "WealthRefreshMinutes": 10, // 财富排行榜刷新间隔（单位为分钟）
                "WalletBankEnabled": true, // 是否启用银行储蓄
                "WalletBankMinDeposit": 10, // 最低存款额，低于该值拒绝
                "WalletBankDailyRate": 0.0005, // 银行日利率（单利，按天计息）
                "WalletInterestTaxRate": 0.1, // 利息税率（从利息中扣除进入钱池）
                "WalletInterestFromPool": true, // 利息优先从手续费钱池支付（钱池不足时按比例降发）
                "RedEnvelopeTargetedEnabled": true, // 是否启用定向红包
                "RedEnvelopeMaxCount": 100 // 单个红包最大份数
            },
            "Chat": { // 聊天强化配置
                "ModuleEnabled": false, // 是否启用聊天强化
                "FormatText": "'<' + {player} + '> ' + ${0}", // 聊天消息格式，其中 ${0} 为玩家聊天内容，支持 LOICollectionA API 变量
                "BlacklistUpload": 10 // 黑名单目标最大上传数量
            },
            "Notice": false, // 是否启用公告栏
            "Market": { // 玩家市场配置
                "ModuleEnabled": false, // 是否启用玩家市场
                "TargetScoreboard": "money", // 玩家市场指定使用 Score 对象
                "MaximumUpload": 20, // 玩家市场最大上传数量
                "BlacklistUpload": 10, // 玩家黑名单目标最大上传数量
                "TradeRequestTimeout": 60, // 玩家交易请求超时时间（单位为秒）
                "TradeTimeout": 90, // 玩家交易超时时间（单位为秒）
                "ProhibitedItems": [], // 玩家市场禁止上传的物品
                "StoreEnabled": true, // 是否启用玩家商店（店铺）功能
                "StoreReviewEnabled": true, // 是否启用商店评价功能
                "StoreMaximumItems": 20, // 单个商店最大上架物品数量
                "StoreCreationCost": 0, // 创建商店所需 Score 费用（从 TargetScoreboard 扣除，为 0 时免费）
                "StoreRankExpression": "0.5 * log1p(transactions30) * clamp(ageDays / 30.0, 0.0, 1.0) + 0.3 * log1p(volume30) * clamp(ageDays / 30.0, 0.0, 1.0) + 0.35 * (smooth(approvedAverage, approvedReviews, globalApprovedAverage, 15.0) - 3.0) * log1p(approved180) + 0.5 * max(0.0, 1.0 - max(ageDays, 0.0) / 7.0) - 3.0 * ratio(badReviews30, reviews30)", // 商店排名表达式（LCUI），可用变量：ageDays、transactions30、volume30、approvedReviews、approvedAverage、approved180、badReviews30、reviews30、globalApprovedAverage；辅助函数：log1p、clamp、min、max、abs、coalesce、ratio、smooth；表达式无效时回退到内置默认值
                "StoreTransactionWindowDays": 30, // 商店交易数据统计窗口（单位为天）
                "StoreRatingWindowDays": 180, // 商店评价数据统计窗口（单位为天）
                "StoreRiskWindowDays": 30, // 商店风险数据统计窗口（单位为天）
                "StoreRankRefreshMinutes": 60, // 商店排行榜刷新间隔（单位为分钟）
                "StoreQuoteEnabled": true, // 是否启用行情聚合（成交均价、成交量与成交额排行）
                "StoreQuoteRefreshMinutes": 30, // 行情刷新间隔（单位为分钟）
                "StoreTransactionTaxRate": 0.0, // 交易税税率（0.0 ~ 1.0，成交价 × 税率向下取整；可被 /market tax 运行时覆盖）
                "StorePriceCeilingRatio": 0.0, // 价格上限比例（基于近 30 天均价，超过均价 × 比例的定价将被拦截，为 0 时关闭）
                "StoreWantedEnabled": true, // 是否启用求购单功能
                "StoreWantedMaxPerPlayer": 5, // 单个玩家最大同时挂单数量
                "StoreWantedExpireDays": 7, // 求购单过期天数（过期后自动退还冻结预付款）
                "StorePartialBuyEnabled": true, // 是否启用求购单部分成交
                "StoreAuctionEnabled": true, // 是否启用拍卖功能
                "StoreAuctionMinDurationMinutes": 30, // 拍卖最短时长（单位为分钟）
                "StoreAuctionMaxDurationHours": 72, // 拍卖最长时长（单位为小时）
                "StoreAuctionMinBidIncrement": 1.05, // 最低加价比例（新出价须高于当前价 × 该比例）
                "StoreAuctionAntiSnipeSeconds": 0, // 防狙击时长（单位为秒，尾盘出价自动延长；为 0 时关闭）
                "StoreRepeatTradeLimit": 3, // 同一交易对重复成交计数上限（超过后不计入行情均价，防刷量）
                "StorePriceOutlierRatio": 0.0 // 离群价过滤比例（偏离近期均价超过该倍数的成交不计入均价，为 0 时关闭）
            },
            "BehaviorEvent": { // 行为事件配置
                "ModuleEnabled": false, // 是否启用行为事件
                "OrganizeRetentionHours": 144, // 行为事件数据保留时长（单位为小时）
                "CleanThresholdEvent": 10000, // 行为事件清理阈值
                "CleanDatabaseInterval": 1, // 数据库自动清理间隔（单位为小时）
                "RefreshIntervalInMinutes": 5, // 行为事件记录间隔（单位为分钟）
                "SingleBacktrackingQuantity": 10000, // 单次回溯事件数量上限（超过上限将拒绝执行；上限内按子区块分批写入区块并发包，批间让出 tick）
                "Events": { // 行为事件配置
                    "onPlayerConnect": { // 玩家连接事件
                        "ModuleEnabled": true, // 是否启用该事件
                        "RecordDatabase": true, // 是否记录到数据库
                        "OutputConsole": true // 是否输出到控制台
                    },
                    "onPlayerDisconnect": { // 玩家断开连接事件
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerChat": { // 玩家聊天事件
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerAddExperience": { // 玩家获得经验事件
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerAttack": { // 玩家攻击事件
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerChangePerm": { // 玩家权限改变事件
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerDestroyBlock": { // 玩家破坏方块事件
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerPlaceBlock": { // 玩家放置方块事件
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerDie": { // 玩家死亡事件
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerPickUpItem": { // 玩家捡起物品事件
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerRespawn": { // 玩家重生事件
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerUseItem": { // 玩家使用物品事件
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onPlayerContainerInteract": { // 玩家容器交互事件
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    },
                    "onBlockExplode": { // 方块爆炸事件
                        "ModuleEnabled": true,
                        "RecordDatabase": true,
                        "OutputConsole": true
                    }
                }
            },
            "Statistics": {
                "ModuleEnabled": false, // 是否启用统计
                "RefreshIntervalInMinutes": 5, // 统计刷新间隔（单位为分钟）
                "RankingPlayerCount": 100, // 排行榜显示数量
                "DatabaseInfo": { // 统计数据库信息（每次退出后记录）
                    "OnlineTime": true, // 是否启用在线时间统计
                    "Kill": true, // 是否启用击杀生物统计
                    "Death": true, // 是否启用死亡统计
                    "Place": true, // 是否启用放置方块统计
                    "Destroy": true, // 是否启用破坏方块统计
                    "Respawn": true, // 是否启用重生统计
                    "Join": true, // 是否启用加入服务器统计
                    "Movement": true, // 是否启用移动与状态统计（距离、跳跃、潜行/疾跑/飞行时间）
                    "Combat": true, // 是否启用战斗统计（玩家击杀、伤害、攻击）
                    "Item": true, // 是否启用物品统计（使用、拾取）
                    "Interaction": true, // 是否启用方块交互统计
                    "Progress": true // 是否启用进度统计（经验、聊天、命令）
                }
            },
            "Web": { // 网页控制台配置
                "ModuleEnabled": false, // 是否启用网页控制台（默认关闭，不监听端口、不创建 web.db）
                "ListenAddress": "127.0.0.1", // 监听地址，默认仅回环；改为 0.0.0.0 需自行承担明文风险
                "ListenPort": 8130, // 监听端口
                "ProcessorThreads": 2, // 协程处理线程数
                "IoThreads": 2, // 异步 IO 线程数
                "MaxConnections": 64, // 最大连接数（HTTP 与 WebSocket）
                "DispatchTimeoutMs": 3000, // 等待游戏线程的超时时间（毫秒）
                "BindCodeTtlSeconds": 300, // 绑定码有效期（秒）
                "BindCodeMaxAttempts": 5, // 每个 IP 绑定接口每分钟请求上限，同时作为连续绑定失败锁定阈值（锁定 15 分钟，持久化）
                "SessionTtlHours": 72, // 会话有效期（小时）
                "MaxSessionsPerPlayer": 3, // 每位玩家最大活跃会话数，超出淘汰最旧会话
                "CookieSecure": true, // 反向代理 HTTPS 时为 true；本地 HTTP 调试需改为 false
                "PublicUrl": "", // 对外访问地址，为空时按请求 Host 推导（用于 CSP 与 Origin 校验）
                "TrustedProxies": [], // 仅信任这些地址的 X-Forwarded-For
                "AllowTransfer": true, // 是否允许网页转账
                "AllowMarket": true, // 是否允许网页购买市场物品
                "AllowChat": true, // 是否允许网页聊天
                "AllowBank": true, // 是否允许网页银行存取（仍需玩家在线）
                "ChatMaxLength": 256, // 单条聊天最大字符数
                "ChatHistorySize": 200 // 内存聊天环形缓冲条数
            }
        },
        "ProtableTool": { // 便携工具配置
            "BasicHook": { // 基础功能配置
                "ModuleEnabled": false, // 是否启用基础功能
                "FakeSeed": "$random" // 假种子配置
            },
            "RedStone": 0, // 红石高频检测，其中为每秒频率（为 0 时不启用）
            "OrderedUI": false // 是否启用有序 UI
        },
        "DatabaseSync": { // 数据库多服同步配置
            "Enabled": false, // 是否启用数据库多服同步
            "NodeId": 1, // 本节点唯一 ID，多机部署时每台服务器只需改这一项
            "BindAddress": "127.0.0.1", // 本节点监听地址（多机部署改为内网地址或 0.0.0.0 并配防火墙）
            "Port": 0, // 本节点监听端口，0 表示按 24457 + NodeId - 1 自动推导
            "Secret": "", // 预共享密钥因子（启用时至少 32 字节，各节点必须一致，建议 openssl rand -hex 32 生成）
            "TrustOnFirstUse": true, // 首次连接验证签名+PSK通过后自动钉住对端公钥；false 则只认白名单公钥
            "HandshakeTimeoutMs": 8000, // 单次握手总时长预算（毫秒）
            "MaxConcurrentHandshakes": 64, // 最大并发握手连接数
            "HandshakeClockSkewMs": 60000, // 握手时间戳最大允许时钟偏差（毫秒）
            "MaxHlcSkewMs": 60000, // 远端变更 HLC 最大允许时钟偏移（毫秒），防时钟投毒
            "Nodes": [ // 集群静态成员列表（各节点保持一致即可，本节点可省略）
                {
                    "NodeId": 1, // 节点 ID
                    "Address": "127.0.0.1", // 节点地址
                    "Port": 0, // 节点端口，0 表示按 24457 + NodeId - 1 自动推导
                    "PublicKey": "" // 可选：对端 Ed25519 公钥（64位hex），填了则强制公钥钉住
                }
            ],
            "Datasets": [ // 参与同步的数据集（内置 SQLite 为 data:<数据库名>；也可显式加入 json:cdk 等 JSON 数据集）
                "data:settings",
                "data:blacklist",
                "data:mute",
                "data:chat",
                "data:market",
                "data:statistics",
                "data:tpa"
            ],
            "Tree": { // 分层树形分发配置
                "MaxDepth": 3, // 分发树最大深度
                "MaxChildren": 8 // 单节点最大子节点数
            },
            "Election": { // 主服选举配置
                "HeartbeatMs": 500, // 主服心跳间隔（单位为毫秒）
                "ElectionTimeoutMinMs": 1200, // 选举超时下限（单位为毫秒）
                "ElectionTimeoutMaxMs": 2400, // 选举超时上限（单位为毫秒）
                "LeaseTtlMs": 3000 // 主服租约时长（单位为毫秒，超时未确认多数派心跳 ack 则退位）
            },
            "Journal": { // 变更日志配置
                "RetentionHours": 72, // 日志保留时长（单位为小时）
                "MaxEntries": 200000, // 单个数据集最大日志条数
                "OfflineGraceMinutes": 30 // 离线节点不阻塞裁剪的宽限时长（单位为分钟，0 表示离线节点始终阻塞裁剪）
            },
            "Transport": { // 传输配置
                "BatchBytes": 262144, // 单个变更批次的字节预算
                "MaxFrameBytes": 8388608, // 单个加密帧的最大字节数
                "BatchWindowMs": 2, // 本地封批最长等待（毫秒）
                "MaxBatchLeaves": 128, // 单个 OriginBatch 最大条数
                "PackBytes": 1048576, // 单个 Pack 明文最大字节数
                "IoThreads": 2, // asio I/O 线程数
                "WorkerThreads": 4, // 验签/应用 worker 线程数
                "QueueBytes": 4194304, // 单连接发送队列上限
                "FrameDeadlineMs": 5000, // 单帧绝对读取截止时间（毫秒）
                "WriteStallMs": 5000, // 写停滞断开阈值（毫秒）
                "DurableWrites": true // 保留字段（SQLite 持久化策略由连接池统一配置）
            },
            "Spine": { // 静态脊树配置
                "Fanout": 5, // 静态树扇出
                "MaxHops": 12, // 逐跳/泛洪 TTL 上限
                "FloodDedupEntries": 4096 // 泛洪去重 LRU 容量
            },
            "Repair": { // 快照与摘要修复配置
                "DigestIntervalSeconds": 300, // 摘要交换周期（秒，0 关闭）
                "SnapshotPageBytes": 262144, // 快照页目标大小
                "SnapshotStageBytes": 67108864, // 单个快照暂存上限
                "SnapshotResumeWindowMs": 600000, // 暂存保留时间（毫秒）
                "MaxInboundSnapshots": 2, // 并发接收快照上限
                "MaxInboundSnapshotBytesPerSecond": 0, // 接收快照每节点限速（字节/秒，0 不限）
                "InstallSnapshot": true // 是否允许按 origin 原子安装快照
            },
            "PlayerFence": { // 玩家写栅栏配置
                "Mode": "Off", // Off / BestEffort / Quorum
                "TimeoutMs": 1500, // 获取与追平总超时（毫秒）
                "BatchWindowMs": 10 // 保留字段（当前栅栏请求立即发送）
            },
            "Diagnostics": { // 诊断日志配置
                "IntervalSeconds": 60, // 周期输出诊断日志的间隔（单位为秒）
                "AlertThrottleSeconds": 300, // 失败/滞后告警的最小节流间隔（单位为秒）
                "LagWarnMs": 5000, // 应用滞后告警阈值（单位为毫秒）
                "Format": "Text" // 周期诊断格式：Text 或 Json
            },
            "Policies": [] // 可选的表同步策略声明：Dataset / Table / Policy（Lww、SingleWriter、KeyOwner、LocalOnly）
        }
    },
    "ClientConfig": { // 客户端配置（仅在客户端目标下生效）
        "Music": { // 客户端「网易云音乐播放通知」模块配置
            "ModuleEnabled": true, // 是否启用该模块
            "SourceAppFilters": [ // 媒体来源白名单，匹配 SourceAppUserModelId 子串，留空表示不限来源
                "cloudmusic",
                "netease"
            ],
            "IgnorePaused": true, // 暂停时是否也弹出（true 为不弹）
            "HoldDuration": 8.0, // 停留时间（单位为秒）
            "CardMaxWidth": 420.0, // 卡片最大宽度（像素）
            "CardMinWidth": 300.0, // 卡片最小宽度（像素）
            "CardPadding": 12.0, // 卡片内边距（像素）
            "TitleFontSize": 24.0, // 标题字号
            "ArtistFontSize": 16.0, // 歌手字号
            "AlbumFontSize": 14.0, // 专辑字号
            "LineSpacing": 8.0, // 各行之间的行距（像素）
            "CoverSize": 64.0, // 卡片内封面边长（像素），设为 0 关闭封面
            "SlideDistance": 48.0, // 滑入 / 滑出的水平位移（像素）
            "VisualizerHeight": 22.0, // 音频可视化高度（像素），设为 0 关闭并跳过音频采集
            "VisualizerBarGap": 2.0, // 可视化条间距（像素）
            "EnterDuration": 0.5, // 滑入动画时长（单位为秒）
            "ExitDuration": 0.4 // 滑出动画时长（单位为秒）
        },
        "LoadingScreen": { // 客户端加载界面模块配置
            "ModuleEnabled": true, // 是否启用该模块
            "RouteKeywords": [ // 加载界面路由关键词，命中任意一项即视为加载中
                "loading",
                "preloading"
            ],
            "Title": "LOADING", // 加载界面标题
            "Tips": [ // 循环展示的提示文本
                "Loading terrain..."
            ],
            "CubeSize": 19.0, // 立方体边长（像素）
            "BarWidth": 440.0 // 进度条宽度（像素）
        }
    },
    "ScriptPermission": { // LCUI 沙箱权限
        "PermissionFilePath": "gui/permission.json" // 权限文件位置
    },
    "LanguageServer": { // LCUI 语言服务
        "enabled": false, // 是否启用
        "port": 9257 // 本地端口
    }
}
```

> [!NOTE]
> 以上内容取自 LOICollectionA 1.19.0 的配置文件结构，对于后续版本的配置文件结构可能会有所不同。

## 模块数据文件

数据文件是指存储在数据库中的数据文件。数据文件是数据库的核心，它存储了数据库中的所有数据。数据文件可以是文本文件、二进制文件或者其他类型的文件。数据文件的格式和内容取决于数据库的类型和应用场景。  

自 1.17.0 起，`LOICollectionA` 的模块数据只走两种载体：

| 载体 | 形态 | 能否直接修改 |
| ---- | ---- | ---- |
| 块存储数据库 | `plugins/LOICollectionA/data/*.db`（SQLite 文件 + 块模型表） | 不建议。表结构由插件在编译期固定，手工改动会破坏 `SchemaMismatch` 校验 |
| JSON 文件 | `notice.json`、`cdk.json` 等 | 可以，配合游戏内编辑器或直接编辑 |

### 数据库文件一览

| 文件 | 归属模块 |
| ---- | ---- |
| `settings.db` | 全局设置 + Wallet / Language / PvP / Chat / Tpa / Market / Statistics / Notice 的公共表 |
| `blacklist.db` | Blacklist（违规词、封禁名单） |
| `mute.db` | Mute（禁言名单） |
| `chat.db` | Chat（聊天记录、拦截规则） |
| `market.db` | Market（市场、商店、求购、拍卖、报价） |
| `statistics.db` | Statistics（玩家统计） |
| `tpa.db` | Tpa（传送请求） |
| `behaviorevent.db` | BehaviorEvent（行为事件日志；恢复数据以二进制 NBT 存储） |
| `sync/identity.db` | 本地身份映射（`uuid ↔ xuid` 与玩家名，仅本机使用，不参与同步） |
| `sync/json_sync.db` | JSON 数据集（`json:*`）的槽位状态、变更日志与同步水位（启用 JSON 同步时自动创建） |

> [!WARNING]
> 1.17.0 把数据层换成了块存储，插件**不会**在启动时重放旧数据。需要保留旧数据时，请手动运行 `scripts/migrate/migrate_block.py`；升级前请先备份 `plugins/LOICollectionA/data` 目录，完整步骤见 [数据迁移](../course/migrate.md)。

> [!TIP]
> 通常情况下，您不需要手动修改数据文件，因为在使用 `LOICollectionA` 的过程中，大部分数据文件都存在内部编辑器。从 1.15.0 起，Menu 与 Shop 改为直接编辑 lcui 数据文件，不再提供游戏内编辑器。

### 数据库多服同步（DatabaseSync）

自 1.19.0 起，多个服务端实例可以通过 `ServerConfig.DatabaseSync` 组成集群，让 SQLite 数据集与 `JsonStorage` JSON 数据集在节点间自动收敛。该功能默认关闭，只同步 `Datasets` 中列出的数据集；`behaviorevent` 不参与同步。JSON 数据集支持 `json:cdk`（兑换码）、`json:notice`（公告内容）、`json:script`（脚本 `storage`）和 `json:playerdata`（脚本 `playerdata`），**需显式加入 `Datasets`**（不在默认七个库中）。

| 字段 | 默认值 | 说明 |
| ---- | ---- | ---- |
| `Enabled` | `false` | 是否启用数据库同步 |
| `NodeId` | `1` | 本节点唯一 ID，必须出现在 `Nodes` 中且不能为 0 |
| `BindAddress` / `Port` | `127.0.0.1` / `0` | 本节点监听地址与端口，默认仅监听本机，多机部署需改为内网地址或 `0.0.0.0` 并限制来源；`Port` 为 `0` 时按 `24457 + NodeId - 1` 自动推导 |
| `Secret` | 空 | 预共享密钥因子，启用时至少 32 字节且需通过熵校验（不同字符 ≥10、香农熵 ≥3.5，过低拒绝启动），所有节点必须一致（建议高熵随机串） |
| `TrustOnFirstUse` | `true` | 首次连接严格验证通过后自动钉住公钥（TOFU）；`false` 为严格公钥白名单模式 |
| `HandshakeTimeoutMs` / `MaxConcurrentHandshakes` | `8000` / `64` | 握手总超时预算与最大并发握手数（握手帧硬上限 64 KiB，防 Slowloris 与内存放大） |
| `HandshakeClockSkewMs` / `MaxHlcSkewMs` | `60000` / `60000` | 握手时间戳窗口与远端 HLC 防时钟投毒偏移上限（毫秒） |
| `Nodes` | `[]` | 集群静态成员列表（`NodeId`、`Address`、`Port`、可选 `PublicKey` 64 位 hex Ed25519 公钥）；`Port` 省略或为 `0` 时按 `24457 + NodeId - 1` 自动推导，未列出本节点时自动补入 |
| `Datasets` | 八个内置库 | 参与同步的数据集名：内置 SQLite 填 `data:<数据库名>`（如 `data:settings`，旧配置裸名会自动规范化），JSON 填 `json:cdk` / `json:notice` / `json:script` / `json:playerdata`，各节点应保持一致 |
| `Tree.MaxDepth` / `MaxChildren` | `3` / `8` | 保留字段，仅做正数校验；实际拓扑由 `Spine.Fanout` 决定 |
| `Election.HeartbeatMs` / `ElectionTimeoutMinMs` / `MaxMs` | `500` / `1200` / `2400` | 主服心跳间隔与随机选举超时上下限（毫秒）；完整 Raft 风格选主使用 PreVote、持久化 `term`/`votedFor` 与投票证明 |
| `Election.LeaseTtlMs` | `3000` | 主服租约时长（毫秒）：超过该时长未通过心跳 ack 确认多数派则退位 |
| `Journal.RetentionHours` / `MaxEntries` / `OfflineGraceMinutes` | `72` / `200000` / `30` | 变更日志保留小时数、单数据集最大条数（超限强制保留最新条数）与离线节点不阻塞裁剪的宽限分钟数（0 表示离线节点始终阻塞裁剪） |
| `Transport.BatchBytes` / `MaxFrameBytes` | `262144` / `8388608` | 单个 `OriginBatch` 字节预算与单个加密帧最大字节数 |
| `Transport.BatchWindowMs` / `MaxBatchLeaves` / `PackBytes` | `2` / `128` / `1048576` | 本地封批最长等待（毫秒）、单批最大叶数（硬上限 128）与单个 `Pack` 明文最大字节数（不超过 `MaxFrameBytes - 256`） |
| `Transport.IoThreads` / `WorkerThreads` / `QueueBytes` | `2` / `4` / `4194304` | asio I/O 线程数、验签/应用 worker 线程数与单连接发送队列上限（控制档另保留 256 KiB） |
| `Transport.FrameDeadlineMs` / `WriteStallMs` / `DurableWrites` | `5000` / `5000` / `true` | 单帧绝对读取截止与写停滞断开阈值（毫秒）；`DurableWrites` 为保留映射字段，SQLite 持久性由连接池统一配置 |
| `Spine.Fanout` / `MaxHops` / `FloodDedupEntries` | `5` / `12` / `4096` | 静态脊树扇出、逐跳/泛洪 TTL 上限与泛洪去重 LRU 容量 |
| `Repair.DigestIntervalSeconds` | `300` | 摘要交换与分歧修复周期（秒，0 关闭） |
| `Repair.SnapshotPageBytes` / `SnapshotStageBytes` | `262144` / `67108864` | 快照页目标大小与单个快照暂存/物化上限 |
| `Repair.SnapshotResumeWindowMs` / `MaxInboundSnapshots` | `600000` / `2` | 快照暂存续传窗口（毫秒）与并发入站快照上限 |
| `Repair.MaxInboundSnapshotBytesPerSecond` / `InstallSnapshot` | `0` / `true` | 接收快照每节点限速（字节/秒，0 不限；超预算页需攒满 1 秒令牌桶）与是否允许按 origin 原子安装快照 |
| `PlayerFence.Mode` / `TimeoutMs` / `BatchWindowMs` | `"Off"` / `1500` / `10` | 玩家写栅栏模式（`Off` / `BestEffort` / `Quorum`）、获取与追平超时（毫秒）；`BatchWindowMs` 为保留字段，启用后玩家规范行写入经捕获层校验 |
| `Diagnostics.IntervalSeconds` / `AlertThrottleSeconds` / `LagWarnMs` / `Format` | `60` / `300` / `5000` / `"Text"` | 周期诊断日志间隔（秒）、失败/滞后告警节流间隔（秒，0 不节流）、应用滞后告警阈值（毫秒）与输出格式（`Text` 或 `Json`） |
| `Policies` | `[]` | 表同步策略声明数组，每项含 `Dataset`、`Table`、`Policy`（`Lww` / `SingleWriter` / `KeyOwner` / `LocalOnly`） |

启用步骤：

1. 为每台服务器分配互不重复的 `NodeId`，在所有服务器的 `Nodes` 中列出全部成员（可省略自己的条目）；各节点配置可保持一致，仅需修改 `NodeId` 与 `BindAddress`（改为本机内网地址），`Port` 保持 `0` 即可按 `24457 + NodeId - 1` 自动分端口；
2. 为所有服务器设置相同且不少于 32 字节的高熵 `Secret`（推荐 `openssl rand -hex 32`），放通节点间的 TCP 监听端口（建议防火墙仅放行集群节点 IP）。传输加密采用 libsodium 套件（Ed25519 双向签名 + 临时 X25519 ECDHE 前向保密 + XChaCha20-Poly1305 AEAD）：每台服务器首次启动自动生成 `data/sync/node_identity.key`，公钥打印在日志 `DatabaseSync node Ed25519 public key`；默认 `TrustOnFirstUse` 会在首次连接双向验证通过后把对端公钥永久钉住到 `data/sync/trusted_nodes.json`（也可预先把各节点公钥填入 `Nodes.PublicKey` 强制钉住）。注意：旧版明文 PSK 握手已不兼容，升级时需全集群同步升级并重启。变更以带批头 Ed25519 签名与 Merkle 根的 `OriginBatch`/`Pack` 传播，接收端按 `origin` 的钉住公钥验签并校验内容；日志缺口过大时向 `origin` 节点定向请求带 `SnapshotManifest` 签名的分页快照，接收端校验 manifest 签名、页哈希与 Merkle 根后按 origin 原子安装并推进水位，恶意节点无法借快照伪造其他来源的数据或篡改同步水位；
3. 将 `Enabled` 设为 `true` 并重启服务器；建议投票节点数量为奇数，节点首次启动后会生成 `election_state` 持久化任期与投票状态；
4. 首次启用前备份 `data` 目录。各节点已有数据会在首次同步时按单元格 LWW 合并，并按 origin 快照替换对应来源的单元格，不会删除整个数据库。

每个开启同步的 SQLite 数据库会新增 `_sync_journal`、`_sync_cells`、`_sync_applied`、`_sync_schema`、`_sync_state` 与 `_sync_compaction` 六张内部表；JSON 数据集的同步状态独立保存在 `data/sync/json_sync.db`，不会改动原 JSON 文件的结构。`data/sync/identity.db` 保存各服自己的 `uuid ↔ xuid` 映射，不会同步到其他服务器。

JSON 同步与玩家身份的要点：

- CDK 新增可选平行数组 `player_xuid` 记录兑换者 xuid，判重同时看 `player`（uuid）和 `player_xuid`（xuid），不依赖 xuid 的旧 CDK 数据照常可用；两个服同时兑换同一非个人 CDK 时，两边的兑换记录会取并集保留；
- `playerdata` 在已知 `xuid` 时以 `x-<xuid>` 为逻辑键跨服同步（本地目录仍是 `player-<uuid>`，不改目录名）；本机还不知道该 `xuid` 对应哪个本地 `uuid` 时，数据先暂存在 `json_sync.db` 中，等玩家进服时再自动合并到 `player-<uuid>` 文件；未记录 `xuid` 的玩家用本机回退键 `l-<nodeId>-<uuid>` 同步，记录 `xuid` 后自动迁移到 `x-<xuid>`。

详细原理、身份规则与排查方法见 [数据库多服同步](../dev/sync.md)。

### permission.json（gui 目录）

`permission.json` 是脚本能力授权文件，位于 `plugins/LOICollectionA/gui/` 目录。它控制每个脚本允许调用的敏感能力：命令执行（`mc::runCmd`）、业务读写（`GUIManager::value/request/callback`）与跨脚本跳转（`GUIManager::open`）。

鉴权分两关：先按脚本的**信任级**检查它是否拥有对应**能力**（粗关），再按每脚本的 id 白名单做精确匹配（细关）；两关都过才放行。

> [!IMPORTANT]
> 授权采用默认拒绝（`defaultPolicy: "deny"`）策略。脚本与授权分离：修改脚本（尤其是 `menu.lcui` / `shop.lcui`）新增能力调用后，必须同步修改 `permission.json`，否则对应调用会被拒绝并记录错误日志。

| 字段 | 类型 | 说明 |
| ---- | ---- | ---- |
| `defaultPolicy` | string | 未在 `scripts` 中列出的脚本的默认策略，`"deny"`（拒绝）或 `"allow"`（放行），建议保持 `"deny"` |
| `scripts.<id>` | object | 脚本授权条目，`<id>` 为脚本短 id（如 `wallet`、`market.auction`、`menu`） |
| `scripts.<id>.enabled` | boolean | 是否允许打开该脚本 |
| `scripts.<id>.commands.allow` | boolean | 是否允许 `mc::runCmd` |
| `scripts.<id>.commands.templates` | string[] | 允许执行的命令白名单（原文精确匹配），为空时即使 `allow` 为 `true` 也拒绝 |
| `scripts.<id>.gui.values` | string[] | 允许的 `GUIManager::value` id 白名单 |
| `scripts.<id>.gui.requests` | string[] | 允许的 `GUIManager::request` id 白名单 |
| `scripts.<id>.gui.callbacks` | string[] | 允许的 `GUIManager::callback` id 白名单 |
| `scripts.<id>.gui.navigations` | string[] | 允许通过 `GUIManager::open` 跳转到的目标脚本 id 或表单 id 白名单；为空时仅允许打开自身 |
| `defaultTrust` | string | 未显式声明 `trust` 的脚本使用的信任级，默认 `"user"`；取值须为 `trustLevels` 中已定义的键 |
| `trustLevels` | object | 信任级 → 能力名数组的映射，例如 `{"user": ["GuiRead","GuiWrite"], "builtin": ["GuiRead","GuiWrite","ServerCommand"]}` |
| `scripts.<id>.trust` | string | 该脚本的信任级，省略时沿用 `defaultTrust`；决定其拥有的能力集合 |
| `budget` | object | 全局执行预算覆盖，可写 `maxInstructions`、`maxWallTimeMs`、`maxFrames` 等键；未写的字段沿用内置默认值 |
| `scripts.<id>.budget` | object | 该脚本的执行预算覆盖，未写的字段沿用根节点 `budget`；键名与取值范围见 [执行预算与调用深度](./lcui.md#执行预算与调用深度) |

每种敏感调用的前置能力如下，缺失则直接拒绝（即使 id 白名单命中）：

| 调用 | 所需能力 |
| ---- | ---- |
| `GUIManager::value` / `GUIManager::request` | `GuiRead` |
| `GUIManager::callback` | `GuiWrite` |
| `GUIManager::open` / `GUIManager::switchTo`（含跨脚本跳转） | `GuiWrite` |
| `mc::runCmd` | `ServerCommand` |
| 读取脚本存储 / 玩家数据 | `StorageRead` / `PlayerDataRead` |
| 写入脚本存储 / 玩家数据 | `StorageWrite` / `PlayerDataWrite` |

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
> `navigations` 只约束**跨脚本**跳转。脚本打开自己的表单（`GUIManager::open("wallet", ...)` 出现在 `wallet` 内）无需授权。跳转的目标脚本自身也必须在 `scripts` 中列出且 `enabled` 为 `true`。

> [!TIP]
> 内置脚本（`blacklist`、`wallet` 等）的授权随插件更新自动维护；`menu` / `shop` 是您自行编写的脚本，其授权需要您根据脚本内实际调用的命令与 GUI id 手动同步。

### 脚本存储（storage / playerdata） {#script-storage}

`storage` 与 `playerdata` 是脚本侧的持久化内置命名空间，底层复用 `JsonStorage`。两者接口一致，区别只在作用域：`storage` 按脚本隔离，`playerdata` 再按玩家隔离。

```lcui
storage::set("enabled", true);
let enabled: optional<bool> = storage::get("enabled");

playerdata::set("points", playerdata::get("points") ?? 0);
if (playerdata::has("points")) [
    print(playerdata::keys());
]
```

| 函数 | 返回 | 说明 |
| --- | --- | --- |
| `get(key)` | 任意值或 `None` | 键不存在时返回 `None` |
| `set(key, value)` | 写入的值 | 支持 `int` / `float` / `string` / `bool` / 普通对象 / 数组 |
| `has(key)` | `bool` | 键是否存在 |
| `remove(key)` | `bool` | 删除并返回是否原本存在 |
| `keys()` | `string[]` | 按插入序返回全部键 |
| `clear()` | `None` | 清空当前作用域 |

作用域与路径：

| 命名空间 | 作用域 | 落盘路径（相对 `plugins/LOICollectionA/data/`） |
| --- | --- | --- |
| `storage` | 当前脚本 | `script/storage/script-<脚本 id>.json` |
| `playerdata` | 当前玩家 + 当前脚本 | `script/playerdata/player-<玩家 id>/script-<脚本 id>.json` |

脚本 id 与玩家 id 中的非 `[A-Za-z0-9_-]` 字节会被百分号编码，避免路径穿越。`storage` 要求调用点拥有脚本上下文，`playerdata` 还要求玩家上下文；缺少上下文会直接报错而不是退化为全局存储。

当 `DatabaseSync` 的 `Datasets` 中分别配置了 `json:script` / `json:playerdata` 时，这两类文件会自动参与多服同步（未配置则完全保持纯本地行为）。`playerdata` 以 xuid 作为第二身份（不强制依赖）：有 xuid 用 `x-<xuid>` 逻辑键，无 xuid 用本机 `uuid` 回退键，本地落盘目录名始终保持 `player-<uuid>`。

能力与限制：

- 读取 `get` / `has` / `keys` 需要 `StorageRead` 或 `PlayerDataRead`，写入 `set` / `remove` / `clear` 需要 `StorageWrite` 或 `PlayerDataWrite`
- 键长上限 512 字节；单个值序列化后上限 1 MiB；单个文件上限 16 MiB（超限拒绝加载）
- 对象 / 数组嵌套深度上限 64；非有限浮点数、原生对象、函数与枚举值不可存储
- 每个值文件在首次访问时加载并缓存，之后读写都作用于内存；`set` / `remove` / `clear` 立即写回磁盘
- 大批量写入会逐次触发整文件保存；需要批量初始化时，优先在脚本外部预置 JSON 文件

### menu.lcui（config 目录）

> 从 LOICollectionA 1.15.0 起，Menu 不再读取 `menu.json`。请在 `plugins/LOICollectionA/config` 目录下自行创建 `menu.lcui`，在文件内直接定义 `MenuData` 并使用 `MenuForm` 打开。表单 ID 对应 `/menu gui <Id>` 中传入的 Id。

> [!IMPORTANT]
> 脚本中的变量必须用 `let` 显式声明（`const` 只用于 `impl` / `trait` 中的关联常量），裸赋值不再隐式创建变量。复制下面的示例时请保留 `let`，否则加载脚本时会报 `Variable 'x' is not declared`，脚本不会启用。详见 [lcui 语法](./lcui.md) 与 [数据迁移](../course/migrate.md)。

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

### shop.lcui（config 目录）

> 从 LOICollectionA 1.15.0 起，Shop 不再读取 `shop.json`。请在 `plugins/LOICollectionA/config` 目录下自行创建 `shop.lcui`，在文件内直接定义 `ShopData` 并使用 `ShopForm` 打开。表单 ID 对应 `/shop gui <Id>` 中传入的 Id。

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

> [!IMPORTANT]
> `menu.lcui` 与 `shop.lcui` 中直接调用的 `mc::runCmd`、`GUIManager::value/request/callback` 等能力受 `plugins/LOICollectionA/gui/permission.json` 管控。修改脚本并新增这类调用后，请同步在 `permission.json` 的 `scripts.menu` / `scripts.shop` 下补充对应的命令模板（`commands.templates`）或 GUI id（`gui.values/requests/callbacks`），否则相关调用会被拒绝并记录错误日志。

> [!TIP]
> 除 Menu 与 Shop 外，其余模块（Blacklist、Mute、Cdk、Chat、Market、Notice、Pvp、Statistics、Tpa、Wallet、Language 等）的界面文件随插件内置在 `plugins/LOICollectionA/gui` 目录下（如 `blacklist.lcui`、`mute.lcui`）。它们随插件更新，不属于可编辑的配置文件，请勿直接修改。（如果需要修改，请深入学习 lcui 具体语法）

### notice.json

> [!NOTE]
> 以下内容取自 LOICollectionA 1.10.0 的 `notice.json` 结构，对于后续版本的 `notice.json` 结构可能会有所不同。  
> 您可以在 `plugins/LOICollectionA/config` 目录下找到 `notice.json` 文件。  

对于内部编辑器，您可以通过以下 [命令](./command.md#notice) 进行编辑

```json
{
    "main": { // 公告ID（不可重复）
        "title": "'Test Notice 123'", // 公告标题
        "content": [ // 公告内容（支持多行）
            "'This is a test text 1'", // 第 1 行内容
            "'This is a test text 2'", // 第 2 行内容
            "'This is a test text 3'" // 第 3 行内容
        ],
        "priority": 0, // 公告优先级
        "poiontout": true // 公告是否在玩家上线时弹出显示
    }
}
```

### cdk.json

> [!NOTE]
> 以下内容取自 LOICollectionA 1.7.0 的 `cdk.json` 结构，对于后续版本的 `cdk.json` 结构可能会有所不同。  
> 您可以在 `plugins/LOICollectionA/config` 目录下找到 `cdk.json` 文件。  

对于内部编辑器，您可以通过以下 [命令](./command.md#cdk) 进行编辑

```json
{
    "cdk": { // CDK ID（不可重复）
        "personal": false, // 是否只能被兑换一次
        "player": [], // 兑换 CDK 的玩家列表
        "scores": { // CDK 给予的Score（可选）
            "money": 100 // CDK 给予的 Score 分数
        },
        "item": [ // CDK 给予的物品（可选）
            { 
                "id": "minecraft:apple", // 物品 ID
                "name": "apple", // 物品名称
                "quantity": 1, // 物品数量
                "specialvalue": 0, // 物品特殊值
                "type": "universal" // 物品解析类型
            },
            {
                "id": "{Count:2b,Damage:0s,Name:'minecraft:apple',WasPickedUp:0b}",
                "type": "nbt"
            }
        ],
        "title": { // CDK 给予的称号（可选）
            "None": 0 // 称号 ID（值为 0 表示永久称号）
        },
        "time": "0" // CDK 删除时间（具体格式为 %Y%m%d%H%M%S，为 0 时永久存在）
    }
}
```

> [!DANGER]
> 在服务器启动时，请不要直接修改数据文件，否则极有可能丢失数据内容。

---

> [!TIP]
> 有时候，朋友真的很好ヾ(•ω•`)o
