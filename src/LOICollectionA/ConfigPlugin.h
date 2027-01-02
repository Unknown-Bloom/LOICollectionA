#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <ll/api/Expected.h>

namespace Config {
    inline constexpr std::string_view DefaultStoreRankExpression =
        "0.5 * log1p(transactions30) * clamp(ageDays / 30.0, 0.0, 1.0) + "
        "0.3 * log1p(volume30) * clamp(ageDays / 30.0, 0.0, 1.0) + "
        "0.35 * (smooth(approvedAverage, approvedReviews, globalApprovedAverage, 15.0) - 3.0) * log1p(approved180) + "
        "0.5 * max(0.0, 1.0 - max(ageDays, 0.0) / 7.0) - "
        "3.0 * ratio(badReviews30, reviews30)";

    struct C_Blacklist {
        bool ModuleEnabled = false;
        bool BroadcastMessage = true;
    };

    struct C_Menu {
        bool ModuleEnabled = false;
        std::string MenuItemId = "minecraft:clock";
        std::string EntranceKey = "main";
        std::string GuiPath = "menu.lcui";
    };

    struct C_Shop {
        bool ModuleEnabled = false;
        std::string GuiPath = "shop.lcui";
    };

    struct C_Tpa {
        bool ModuleEnabled = false;
        std::string TargetScoreboard = "money";
        int BlacklistUpload = 10;
        int RequestRequired = 100;
        int RequestTimeout = 60;
        int RequestUpload = 5;
    };

    struct C_Monitor {
        bool ModuleEnabled = false;

        struct C_BelowName {
            bool ModuleEnabled = true;
            int RefreshInterval = 20;
            int RefreshDisplayInterval = 100;
            std::vector<std::vector<std::string>> Pages{{ "{player}" }};
        } BelowName;

        struct C_ServerToast {
            bool ModuleEnabled = true;
            struct C_Messager {
                bool join = true;
                bool leave = true;
            } Messager;
        } ServerToast;

        struct C_ChangeScore {
            bool ModuleEnabled = true;
            std::vector<std::string> ScoreboardLists{};
        } ChangeScore;

        struct C_DisableCommand {
            bool ModuleEnabled = true;
            std::vector<std::string> CommandLists{};
        } DisableCommand;
        
        struct C_DynamicMotd {
            bool ModuleEnabled = true;
            int RefreshInterval = 200;
            std::vector<std::string> Pages{ "'Players: ' + {server_player_online} + '/' + {server_player_max}" };
        } DynamicMotd;

        struct C_Sidebar {
            bool ModuleEnabled = true;
            int RefreshInterval = 20;
        
            std::vector<std::string> Titles{ "'Title'" };
            std::vector<std::vector<std::string>> Pages{ { "'Content'" } };
        } Sidebar;
    };

    struct C_Pvp {
        bool ModuleEnabled = false;
        struct C_ExtraListener {
            bool onActorHurt = true;
            bool onSplashPotion = true;
            bool onProjectileHit = true;
        } ExtraListener;
    };

    struct C_Wallet {
        bool ModuleEnabled = false;
        std::string TargetScoreboard = "money";
        double ExchangeRate = 0.1;
        int RedEnvelopeTimeout = 60;

        bool WalletHistoryEnabled = true;
        int WalletHistoryRetentionDays = 90;

        int TransferMinAmount = 1;
        long long TransferDailyLimit = 0;
        long long TransferConfirmThreshold = 1000;
        int TransferCooldownSeconds = 0;

        int WealthTopSize = 50;
        int WealthRefreshMinutes = 10;

        bool WalletBankEnabled = true;
        long long WalletBankMinDeposit = 10;
        double WalletBankDailyRate = 0.0005;
        double WalletInterestTaxRate = 0.1;
        bool WalletInterestFromPool = true;

        bool RedEnvelopeTargetedEnabled = true;
        int RedEnvelopeMaxCount = 100;
    };

    struct C_Chat {
        bool ModuleEnabled = false;
        std::string FormatText = "'<' + {player} + '> ' + ${0}";
        int BlacklistUpload = 10;
    };

    struct C_Market {
        bool ModuleEnabled = false;
        std::string TargetScoreboard = "money";
        int MaximumUpload = 20;
        int BlacklistUpload = 10;
        int TradeRequestTimeout = 60;
        int TradeTimeout = 90;
        std::vector<std::string> ProhibitedItems{};

        bool StoreEnabled = true;
        bool StoreReviewEnabled = true;
        int StoreMaximumItems = 20;
        int StoreCreationCost = 0;
        std::string StoreRankExpression{DefaultStoreRankExpression};
        int StoreTransactionWindowDays = 30;
        int StoreRatingWindowDays = 180;
        int StoreRiskWindowDays = 30;
        int StoreRankRefreshMinutes = 60;

        bool StoreQuoteEnabled = true;
        int StoreQuoteRefreshMinutes = 30;
        double StoreTransactionTaxRate = 0.0;
        double StorePriceCeilingRatio = 0.0;

        bool StoreWantedEnabled = true;
        int StoreWantedMaxPerPlayer = 5;
        int StoreWantedExpireDays = 7;
        bool StorePartialBuyEnabled = true;

        bool StoreAuctionEnabled = true;
        int StoreAuctionMinDurationMinutes = 30;
        int StoreAuctionMaxDurationHours = 72;
        double StoreAuctionMinBidIncrement = 1.05;
        int StoreAuctionAntiSnipeSeconds = 0;
        int StoreRepeatTradeLimit = 3;
        double StorePriceOutlierRatio = 0.0;
    };

    struct C_BehaviorEvent {
        bool ModuleEnabled = false;
        int OrganizeRetentionHours = 144;
        int CleanThresholdEvent = 10000;
        int CleanDatabaseInterval = 1;
        int RefreshIntervalInMinutes = 5;
        int SingleBacktrackingQuantity = 10000;

        struct C_Events {
            struct C_onPlayerConnect {
                bool ModuleEnabled = true;
                bool RecordDatabase = true;
                bool OutputConsole = true;
            } onPlayerConnect;
            struct C_onPlayerDisconnect {
                bool ModuleEnabled = true;
                bool RecordDatabase = true;
                bool OutputConsole = true;
            } onPlayerDisconnect;
            struct C_onPlayerChat {
                bool ModuleEnabled = true;
                bool RecordDatabase = true;
                bool OutputConsole = true;
            } onPlayerChat;
            struct C_onPlayerAddExperience {
                bool ModuleEnabled = true;
                bool RecordDatabase = true;
                bool OutputConsole = true;
            } onPlayerAddExperience;
            struct C_onPlayerAttack {
                bool ModuleEnabled = true;
                bool RecordDatabase = true;
                bool OutputConsole = true;
            } onPlayerAttack;
            struct C_onPlayerChangePerm {
                bool ModuleEnabled = true;
                bool RecordDatabase = true;
                bool OutputConsole = true;
            } onPlayerChangePerm;
            struct C_onPlayerDestroyBlock {
                bool ModuleEnabled = true;
                bool RecordDatabase = true;
                bool OutputConsole = true;
            } onPlayerDestroyBlock;
            struct C_onPlayerPlaceBlock {
                bool ModuleEnabled = true;
                bool RecordDatabase = true;
                bool OutputConsole = true;
            } onPlayerPlaceBlock;
            struct C_onPlayerDie {
                bool ModuleEnabled = true;
                bool RecordDatabase = true;
                bool OutputConsole = true;
            } onPlayerDie;
            struct C_onPlayerPickUpItem {
                bool ModuleEnabled = true;
                bool RecordDatabase = true;
                bool OutputConsole = true;
            } onPlayerPickUpItem;
            struct C_onPlayerRespawn {
                bool ModuleEnabled = true;
                bool RecordDatabase = true;
                bool OutputConsole = true;
            } onPlayerRespawn;
            struct C_onPlayerUseItem {
                bool ModuleEnabled = true;
                bool RecordDatabase = true;
                bool OutputConsole = true;
            } onPlayerUseItem;
            struct C_onPlayerContainerInteract {
                bool ModuleEnabled = true;
                bool RecordDatabase = true;
                bool OutputConsole = true;
            } onPlayerContainerInteract;
            struct C_onBlockExplode {
                bool ModuleEnabled = true;
                bool RecordDatabase = true;
                bool OutputConsole = true;
            } onBlockExplode;
        } Events;
    };

    struct C_Statistics {
        bool ModuleEnabled = false;
        int RefreshIntervalInMinutes = 5;
        int RankingPlayerCount = 100;

        struct C_DatabaseInfo {
            bool OnlineTime = true;
            bool Kill = true;
            bool Death = true;
            bool Place = true;
            bool Destroy = true;
            bool Respawn = true;
            bool Join = true;
            bool Movement = true;
            bool Combat = true;
            bool Item = true;
            bool Interaction = true;
            bool Progress = true;
        } DatabaseInfo;
    };

    struct C_Web {
        bool ModuleEnabled = false;
        std::string ListenAddress = "127.0.0.1";
        int ListenPort = 8130;
        int ProcessorThreads = 2;
        int IoThreads = 2;
        int MaxConnections = 64;
        int DispatchTimeoutMs = 3000;
        int BindCodeTtlSeconds = 300;
        int BindCodeMaxAttempts = 5;
        int SessionTtlHours = 72;
        int MaxSessionsPerPlayer = 3;
        bool CookieSecure = true;
        std::string PublicUrl;
        std::vector<std::string> TrustedProxies{};
        bool AllowTransfer = true;
        bool AllowMarket = true;
        bool AllowChat = true;
        bool AllowBank = true;
        int ChatMaxLength = 256;
        int ChatHistorySize = 200;
    };

    struct C_ServerPlugins {
        C_Blacklist Blacklist;

        bool Mute = false;
        bool Cdk = false;

        C_Menu Menu;
        C_Tpa Tpa;
        
        C_Shop Shop;

        C_Monitor Monitor;
        C_Pvp Pvp;
        C_Wallet Wallet;
        C_Chat Chat;

        bool Notice = false;

        C_Market Market;
        C_BehaviorEvent BehaviorEvent;
        C_Statistics Statistics;

        C_Web Web;
    };

    struct C_BasicHook {
        bool ModuleEnabled = false;
        std::string FakeSeed = "$random";
    };

    struct C_ServerProtableTool {
        C_BasicHook BasicHook;

        int RedStone = 0;
        bool OrderedUI = false;
    };


    struct C_DatabaseSyncNode {
        std::uint64_t NodeId = 0;
        std::string Address;
        std::uint16_t Port = 0;
        std::string PublicKey;
    };

    struct C_DatabaseSyncTree {
        int MaxDepth = 3;
        int MaxChildren = 8;
    };

    struct C_DatabaseSyncElection {
        int HeartbeatMs = 500;
        int ElectionTimeoutMinMs = 1200;
        int ElectionTimeoutMaxMs = 2400;
        int LeaseTtlMs = 3000;
    };

    struct C_DatabaseSyncJournal {
        int RetentionHours = 72;
        int MaxEntries = 200000;
        int OfflineGraceMinutes = 30;
    };

    struct C_DatabaseSyncTransport {
        long long BatchBytes = 262144;
        long long MaxFrameBytes = 8388608;
        int BatchWindowMs = 2;
        int MaxBatchLeaves = 128;
        long long PackBytes = 1048576;
        int IoThreads = 2;
        int WorkerThreads = 4;
        long long QueueBytes = 4194304;
        int FrameDeadlineMs = 5000;
        int WriteStallMs = 5000;
        bool DurableWrites = true;
    };

    struct C_DatabaseSyncSpine {
        int Fanout = 5;
        int MaxHops = 12;
        int FloodDedupEntries = 4096;
    };

    struct C_DatabaseSyncRepair {
        int DigestIntervalSeconds = 300;
        int SnapshotPageBytes = 262144;
        long long SnapshotStageBytes = 67108864;
        int SnapshotResumeWindowMs = 600000;
        int MaxInboundSnapshots = 2;
        long long MaxInboundSnapshotBytesPerSecond = 0;
        bool InstallSnapshot = true;
    };

    struct C_DatabaseSyncPlayerFence {
        std::string Mode = "Off";
        int TimeoutMs = 1500;
        int BatchWindowMs = 10;
    };

    struct C_DatabaseSyncDiagnostics {
        int IntervalSeconds = 60;
        int AlertThrottleSeconds = 300;
        int LagWarnMs = 5000;
        std::string Format = "Text";
    };

    struct C_DatabaseSyncPolicy {
        std::string Dataset;
        std::string Table;
        std::string Policy = "Lww";
    };

    struct C_DatabaseSync {
        bool Enabled = false;
        std::uint64_t NodeId = 1;
        std::string BindAddress = "127.0.0.1";
        std::uint16_t Port = 0;
        std::string Secret;
        bool TrustOnFirstUse = true;
        int HandshakeTimeoutMs = 8000;
        int MaxConcurrentHandshakes = 64;
        int HandshakeClockSkewMs = 60000;
        int MaxHlcSkewMs = 60000;
        std::vector<C_DatabaseSyncNode> Nodes{};
        std::vector<std::string> Datasets{
            "data:settings", "data:blacklist", "data:mute", "data:chat", "data:market", "data:statistics", "data:tpa", "data:web"
        };
        C_DatabaseSyncTree Tree;
        C_DatabaseSyncElection Election;
        C_DatabaseSyncJournal Journal;
        C_DatabaseSyncTransport Transport;
        C_DatabaseSyncSpine Spine;
        C_DatabaseSyncRepair Repair;
        C_DatabaseSyncPlayerFence PlayerFence;
        C_DatabaseSyncDiagnostics Diagnostics;
        std::vector<C_DatabaseSyncPolicy> Policies{};
    };

    struct C_ServerConfig {
        C_ServerPlugins Plugins;
        C_ServerProtableTool ProtableTool;
        C_DatabaseSync DatabaseSync;
    };

    struct C_ScriptPermission {
        std::string PermissionFilePath = "gui/permission.json";
    };

    struct C_Music {
        bool ModuleEnabled = true;

        std::vector<std::string> SourceAppFilters{ "cloudmusic", "netease" };

        bool IgnorePaused = true;

        double HoldDuration = 8.0;

        float CardMaxWidth = 420.0f;
        float CardMinWidth = 300.0f;
        float CardPadding = 12.0f;

        float TitleFontSize = 24.0f;
        float ArtistFontSize = 16.0f;
        float AlbumFontSize = 14.0f;

        float LineSpacing = 8.0f;

        float CoverSize = 64.0f;

        float SlideDistance = 48.0f;

        float VisualizerHeight = 22.0f;
        float VisualizerBarGap = 2.0f;

        float EnterDuration = 0.5f;
        float ExitDuration = 0.4f;
    };

    struct C_LoadingScreen {
        bool ModuleEnabled = true;

        std::vector<std::string> RouteKeywords{ "loading", "preloading" };

        std::string Title = "LOADING";
        std::vector<std::string> Tips{ "Loading terrain..." };

        float CubeSize = 19.0f;
        float BarWidth = 440.0f;
    };

    struct C_ClientConfig {
        C_Music Music;
        C_LoadingScreen LoadingScreen;
    };

    struct C_LanguageServer {
        bool enabled = false;
        std::uint16_t port = 9257;
    };

    struct C_Config {
        int version = 0;
        std::string ConsoleLanguage = "system";

        C_ServerConfig ServerConfig;
        C_ClientConfig ClientConfig;
        C_ScriptPermission ScriptPermission;
        C_LanguageServer LanguageServer;
    };
    
    std::string GetVersion();

    void SynchronousPluginConfigVersion(C_Config& config);

    ll::Expected<void> SynchronousPluginConfigType(C_Config& config, const std::string& path);
}
