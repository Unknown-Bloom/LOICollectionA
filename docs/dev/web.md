# 网页控制台（WebPlugin）

`WebPlugin` 为玩家提供浏览器入口：绑定游戏账号后，可在网页查看余额、流水、排行榜，进行转账、银行存取、购买市场挂单与全服聊天。网页与游戏内共用同一套业务逻辑，所有会修改游戏状态的写操作都在游戏线程执行。

## 架构

```
浏览器 ──HTTP/WS──► WebServer（oatpp 1.4.0 + oatpp-websocket 1.4.0）
                      ├─ WebController  控制器工厂，按领域注册多个 ApiController
                      │    ├─ WebAuthController           绑定、会话、WebSocket 握手
                      │    ├─ WebWalletController         总览、流水、转账、银行
                      │    ├─ WebMarketListingController  挂单、背包、行情、报告
                      │    ├─ WebMarketStoreController    商店、商品、评价
                      │    ├─ WebMarketTradeController    求购、拍卖
                      │    ├─ WebCommunityController      聊天、公告、榜单
                      │    └─ WebStaticController         静态资源
                      ├─ WebSupport     请求解析、统一响应/错误映射、幂等与派发辅助
                      ├─ WebStore       web.db（绑定码、会话、幂等、待领取）
                      ├─ WebAuth        绑定码、会话、Cookie、摘要
                      ├─ WebHub         WebSocket 订阅表、每连接发送队列、聊天环形缓冲
                      ├─ WebDispatch    游戏线程派发（结果槽 + oatpp::async::Lock 挂起）
                      └─ WebRateLimiter 内存令牌桶（LRU 上限 1024）
```

- 读路径（挂单、商店榜、流水、聊天历史、排行榜快照）在 executor 线程完成，不进入游戏线程。
- 写路径（转账、银行存取、市场购买、聊天发送）通过 `WebDispatch` 投递到游戏线程，协程以 `oatpp::async::Lock::waitAsync()` 挂起而不占用线程；超时返回 `504 request_timeout`，游戏线程稍后完成时仍会写回幂等终态。
- 浏览器静态资源从插件目录 `web/` 在启动时读入内存，带 ETag 直出；未启用模块时不监听端口、不创建 `web.db`、不注册命令与事件监听。
- 控制器与支持层均使用 pimpl（`struct Impl` + `std::unique_ptr<Impl>`）隐藏实现细节；DTO 按领域拆分为 `include/server/Plugins/web/dto/WebDto*.h`，由 `WebDto.h` 汇总。oatpp 头文件仅出现在 `modules/server/Plugins/web/**.cpp`、内部 `detail/` 头与 `dto/` 头，公共模块头（`WebPlugin.h`、`WebSchema.h`）与 `Global.h` 不包含 oatpp。
- oatpp 1.4.0 与 oatpp-websocket 1.4.0 通过项目内本地包仓库 `scripts/third_party/xmake-repo` 固定源码提交与 SHA-256。

## 配置

在 `config.json` 的 `ServerConfig.Plugins.Web` 中配置，默认 `ModuleEnabled=false`。完整字段见 [数据文件](../md/data.md)。

最小启用示例：

```json
"Web": {
    "ModuleEnabled": true,
    "ListenAddress": "127.0.0.1",
    "ListenPort": 8130,
    "CookieSecure": false
}
```

## 绑定与认证

1. 玩家在游戏内执行 `/web bind`，获得 6 位一次性绑定码（默认 300 秒有效，旧码立即失效，回复仅发给本人）。
2. 网页 `POST /api/auth/bind {code}` 换取会话；令牌 32 字节随机（base64url），数据库只保存 SHA-256 摘要。
3. Cookie 为 `loi_session`，`HttpOnly; SameSite=Strict; Path=/`，`CookieSecure=true` 时附加 `Secure`。每位玩家最多保留 3 个会话，超出淘汰最旧会话并断开对应 WebSocket。
4. 身份只来自 Cookie；写请求额外要求 `Origin` 与 `Host`（或 `PublicUrl`）一致以及 `X-LOI-Client: web`，配合 `SameSite=Strict` 形成双层 CSRF 防护。
5. 请求体上限 64 KB，JSON 反序列化启用 `allowUnknownFields=false`，未知字段、缺字段与类型不符统一返回 `400 invalid_argument`。

## 接口

响应统一为 `{"ok":true,"data":...}` 或 `{"ok":false,"error":{"code":"...","message":"..."}}`。

| 方法 | 路径 | 说明 |
| --- | --- | --- |
| POST | `/api/auth/bind` | 绑定码换取会话 |
| POST | `/api/auth/logout` | 注销当前会话 |
| GET | `/api/session` | 会话信息、模块开关与前端配置 |
| GET | `/api/overview` | 余额、银行、排名、在线人数、最近 5 条流水与服务器状态（含当前节点、玩家节点、集群在线节点数、CPU/内存/运行时间） |
| GET | `/api/wallet/ledger?before=&limit=` | 流水分页，游标为 `(time_ns, id)` |
| POST | `/api/wallet/transfer` | 转账，需 `Idempotency-Key` |
| GET | `/api/wallet/bank` | 银行本金与待结利息 |
| POST | `/api/wallet/bank/deposit` / `withdraw` | 银行存取，要求玩家在线 |
| GET | `/api/notices` | 公告列表（按优先级排序，含正文与弹窗标记） |
| GET | `/api/market/items?q=&sort=&before=&limit=` | 挂单搜索、排序与分页 |
| POST | `/api/market/items/:id/buy` | 购买挂单，需 `Idempotency-Key`，物品进入待领取队列 |
| GET | `/api/market/my/items` | 当前玩家挂单 |
| POST | `/api/market/items` | 从背包上架挂单，需在线与 `Idempotency-Key` |
| POST | `/api/market/items/:id/offshelf` | 下架挂单并退回物品，需在线与 `Idempotency-Key` |
| GET | `/api/market/inventory` | 当前玩家可上架背包物品，需在线 |
| GET | `/api/market/stores` | 商店榜快照 |
| GET | `/api/market/stores/all` | 全部商店列表 |
| GET | `/api/market/stores/:id/items` | 商店详情与商品列表 |
| POST/DELETE | `/api/market/stores` | 创建/解散商店，需在线与 `Idempotency-Key` |
| POST | `/api/market/stores/items` | 上传商店商品，需在线与 `Idempotency-Key` |
| POST | `/api/market/stores/items/:id/offshelf` / `buy` | 下架/购买商店商品，需在线与 `Idempotency-Key` |
| GET/POST | `/api/market/stores/:id/reviews` | 查看已审核评价 / 提交评价，写操作需在线与 `Idempotency-Key` |
| GET/POST | `/api/market/wanted` | 求购列表 / 发布求购，写操作需在线与 `Idempotency-Key` |
| POST | `/api/market/wanted/:id/fill` / `cancel` | 供货/取消求购，需在线与 `Idempotency-Key` |
| GET/POST | `/api/market/auctions` | 拍卖列表 / 发布拍卖，写操作需在线与 `Idempotency-Key` |
| POST | `/api/market/auctions/:id/bid` | 拍卖出价，需在线与 `Idempotency-Key` |
| GET | `/api/market/quote?item=` | 物品行情报价 |
| GET | `/api/market/report?days=` | 市场成交报告与成交量/成交额排行 |
| GET | `/api/chat/history?before=&limit=` | 内存聊天历史（服务启动后） |
| POST | `/api/chat/messages` | 发送全服聊天 |
| GET | `/api/ranking/wealth` / `stores` | 财富榜与商店榜 |
| GET | `/api/ws` | WebSocket 升级 |

错误码：`invalid_argument`(400)、`payload_too_large`(413)、`unauthorized`(401)、`forbidden`(403)、`module_disabled`(403)、`not_found`(404)、`player_offline`(409)、`insufficient_balance`(409)、`confirm_required`(409)、`below_minimum`/`below_min_deposit`(409)、`cooldown_active`/`daily_limit_exceeded`(429)、`idempotency_conflict`(409)、`rate_limited`(429)、`muted`(409)、`request_timeout`(504)、`internal_error`(500)。

## 余额与离线写操作

- 在线：可用余额为记分板值；离线：可用余额为 `wallet.balance`。
- `wallet.score` 记录离线期间尚未并入记分板的净变动（正为入账，负为扣款）；`wallet.balance = 记分板余额 + wallet.score`。
- `PlayerJoin` 按符号结算 `wallet.score` 并刷新快照；离线转账/收款在 `score` 与 `balance` 上同步增减。
- 网页转账复用游戏内风控（最小额、冷却、日限额、大额确认、手续费），失败时立即冲正付款方扣款。
- 网页购买市场挂单：校验挂单 → 扣款 → 删除挂单 → 卖家入账（在线加记分板，离线加市场 `score`）→ 发布 `MarketItemSoldEvent`；物品写入 `web_delivery`，玩家下次上线时统一发放，背包满则保留队列并提示。

## 幂等

转账与购买必须携带 `Idempotency-Key`（`[A-Za-z0-9_-]{8,64}`）。状态机：不存在则写入 `pending` 并进入游戏线程；`completed` 直接返回缓存响应；`pending` 返回 `409 idempotency_conflict`（附 `Retry-After: 1`）。终态由游戏线程闭包写回；失败删除键以允许重试。

## WebSocket

- 握手校验会话、`Origin`、IP 限流（6 次/分钟）与每会话最多 2 条连接。
- 下行事件：`chat.message`、`presence`、`wallet.transfer`（仅收付双方）、`market.sold`（仅买卖双方）、`delivery.queued`（本人）、`session.expired`。
- 每连接有界发送队列（64 条），单独写协程串行消费；队列满或空闲 90 秒即断开；单帧上限 4 KB。
- 客户端仅发送 `{"type":"ping"}`，服务端回复 `pong` 事件。

## 反向代理与安全

- 默认仅监听 `127.0.0.1:8130`，建议由 Caddy / Nginx 终止 TLS。
- 反代需保留原始 `Host`，或配置 `PublicUrl`（用于 CSP 的 `ws/wss` 源与 Origin 校验）；HTTPS 下保持 `CookieSecure=true`。
- 仅当直连对端位于 `TrustedProxies` 时才解析 `X-Forwarded-For` 最右非信任项。
- 响应头包含 CSP（无 `unsafe-inline`）、`X-Content-Type-Options: nosniff`、`X-Frame-Options: DENY`、`Referrer-Policy: no-referrer`；`/api` 一律 `Cache-Control: no-store`。
- 前端无内联脚本、内联事件与 `style` 属性，所有动态文本按纯文本转义写入。

## 数据表

`DataPath/web.db`（默认通过 `data:web` 参与 `DatabaseSync`，用于多节点共享绑定码、会话、幂等与待领取队列）：

| 表 | 说明 |
| --- | --- |
| `WebBind` | 一次性绑定码摘要、玩家、过期时间 |
| `WebSession` | 会话令牌摘要、玩家、创建/过期/最后活跃时间 |
| `WebIdempotency` | 幂等键、动作、状态、缓存响应、TTL |
| `WebDelivery` | 网页购买待领取物品，`node_id` 标明由哪个节点在玩家下次加入时发放 |
| `WebNodePresence` | 各节点在线玩家与心跳时间，用于将购买目标路由到玩家所在节点 |

- 总览接口返回当前节点号、玩家所在节点号（在线时）、集群在线服务器数（未启用同步时固定为 1）以及 CPU/内存占用、运行时间、在线人数等服务器状态。
- 网页购买会优先把 `node_id` 写为玩家当前在线节点（本地在线或通过 `WebNodePresence` 判断），玩家不在线时写为当前处理请求的节点；只有 `node_id` 匹配的节点会在玩家加入时执行发放。
- `TimerManager` 每 5 分钟清理过期绑定码、会话与幂等记录，并断开过期会话的 WebSocket。

## 测试

- `tests/server/modules/Plugins/WebStoreTest.cpp`：绑定码生命周期、会话淘汰与清理、幂等状态机、待领取队列。
- `tests/server/modules/Plugins/WebAuthTest.cpp`：校验函数、绑定/会话流程、Host/Origin 判定。
- `tests/server/modules/Plugins/WebHubTest.cpp`：聊天环形缓冲、游标分页与广播事件。
- `tests/server/modules/Plugins/WebStatusTest.cpp`：服务器状态采集与边界值。
- `tests/server/modules/Plugins/WebRateLimiterTest.cpp`：令牌桶阈值、时间窗与 LRU 上限。
- `tests/server/modules/Plugins/WebDtoTest.cpp`：严格 JSON 字段校验与统一错误包序列化。
- `tests/server/modules/Plugins/WebDispatchTest.cpp`：游戏线程超时与停止完成结果槽。
- `tests/server/modules/Plugins/WalletHeadlessTest.cpp`：离线余额不变量、转账风控、流水游标。
- `tests/server/modules/Plugins/ChatHeadlessTest.cpp`：网页广播、事件发布与禁言拒绝。
- `tests/server/modules/Plugins/MarketHeadlessTest.cpp`：挂单分页与 headless 购买。
- `tests/server/modules/Plugins/wallet/WalletLedgerTest.cpp`：流水分页游标与同时间戳主键排序。
