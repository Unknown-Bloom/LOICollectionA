# Web Console (WebPlugin)

`WebPlugin` gives players a browser entry point: after binding the game account, players can view balance, ledger and rankings, transfer funds, use the bank, buy market listings, and use global chat. The web console shares the same business logic as in-game commands; every write that mutates game state runs on the game thread.

## Architecture

```
Browser ──HTTP/WS──► WebServer (oatpp 1.4.0 + oatpp-websocket 1.4.0)
                      ├─ WebController  controller factory registering domain controllers
                      │    ├─ WebAuthController           bind, session, WebSocket handshake
                      │    ├─ WebWalletController         overview, ledger, transfer, bank
                      │    ├─ WebMarketListingController  listings, inventory, quote, report
                      │    ├─ WebMarketStoreController    stores, items, reviews
                      │    ├─ WebMarketTradeController    wanted orders, auctions
                      │    ├─ WebCommunityController      chat, notices, rankings
                      │    ├─ WebAdminController          admin session management and audit log
                      │    └─ WebStaticController         static assets
                      ├─ WebSupport     request parsing, response/error mapping, idempotency and dispatch helpers
                      ├─ WebStore       web.db (bind codes, sessions, idempotency, audit, bind attempts)
                      ├─ PlayerDeliveryStore  market.db (generic player-delivery queue)
                      ├─ WebAuth        bind codes, sessions, cookies, digests
                      ├─ WebHub         WebSocket subscriptions, per-connection queue, chat ring buffer
                      ├─ WebDispatch    game-thread dispatch (result slot, bounded queue backpressure + oatpp::async::Lock suspend)
                      └─ WebRateLimiter in-memory token buckets (LRU cap 1024)
```

- Read paths (listings, store ranking, ledger, chat history, ranking snapshots) run on executor threads and never enter the game thread.
- Write paths (transfer, bank, market purchase, chat, inventory read) are dispatched through `WebDispatch` to the game thread; coroutines suspend with `oatpp::async::Lock::waitAsync()` without occupying a thread. Timeouts return `504 request_timeout`; a full queue (default 256) returns `503 queue_full` as backpressure; the game thread still writes the idempotency terminal state when it finishes.
- Static assets are loaded from `<modDir>/web` into memory at startup and served with ETag. When the module is disabled, no port is opened, no `web.db` is created, and no command or event listener is registered.
- Controllers and the support layer hide implementation details with pimpl (`struct Impl` + `std::unique_ptr<Impl>`). DTOs are split by domain into `include/server/Plugins/web/dto/WebDto*.h` and aggregated by `WebDto.h`. oatpp headers appear only in `modules/server/Plugins/web/**.cpp`, internal `detail/` headers and `dto/` headers, while public module headers (`WebPlugin.h`, `WebSchema.h`) and `Global.h` do not include oatpp.
- oatpp 1.4.0 and oatpp-websocket 1.4.0 are pinned by source commit and SHA-256 through the project-local package repository `scripts/third_party/xmake-repo`.

## Configuration

Configure under `ServerConfig.Plugins.Web` in `config.json`; `ModuleEnabled=false` by default. See [data files](/en/md/data) for the full field list.

Minimal example:

```json
"Web": {
    "ModuleEnabled": true,
    "ListenAddress": "127.0.0.1",
    "ListenPort": 8130,
    "CookieSecure": false
}
```

## Binding and authentication

1. Run `/web bind` in game to receive a 10-character one-time code (300 seconds by default, old codes invalidated immediately, reply sent only to the player). If the command executor has `GameDirectors` permission or above, the bound web session automatically gains admin rights.
2. `POST /api/auth/bind {code}` exchanges the code for a session; the token is 32 random bytes (base64url) and only its SHA-256 digest is stored. After 5 failed attempts (`BindCodeMaxAttempts`) from the same source, binding is locked for 15 minutes; failure counts and lock expiry persist in the `WebBindAttempt` table across restarts.
3. The cookie is `loi_session` with `HttpOnly; SameSite=Strict; Path=/`, plus `Secure` when `CookieSecure=true`. Up to 3 sessions per player are kept; the oldest is evicted and its WebSocket connections are closed.
4. Identity comes only from the cookie. Write requests also require `Origin` matching `Host` (or `PublicUrl`) and `X-LOI-Client: web`, forming double CSRF protection with `SameSite=Strict`.
5. Request bodies are capped at 64 KB; JSON deserialization uses `allowUnknownFields=false`, so unknown/missing fields and type mismatches return `400 invalid_argument`.
6. Binding, logout and admin revocation are recorded in the `WebAudit` table (kept 30 days). Admins may only view/revoke sessions and inspect audit logs; they cannot operate other players' wallets or market assets. In-game admins can run `/web revoke <player>` to revoke all web sessions of a player.

## Endpoints

Responses are `{"ok":true,"data":...}` or `{"ok":false,"error":{"code":"...","message":"..."}}`.

| Method | Path | Description |
| --- | --- | --- |
| POST | `/api/auth/bind` | Exchange bind code for session |
| POST | `/api/auth/logout` | Log out current session |
| GET | `/api/session` | Session info, module switches and frontend config |
| GET | `/api/overview` | Balance, bank, rank, online count, recent 5 ledger entries and server status (current node, CPU/memory/uptime) |
| GET | `/api/wallet/ledger?before=&limit=` | Ledger page; cursor is `(time_ns, id)` |
| POST | `/api/wallet/transfer` | Transfer; requires `Idempotency-Key` |
| GET | `/api/wallet/bank` | Bank principal and pending interest |
| POST | `/api/wallet/bank/deposit` / `withdraw` | Bank operations; player must be online |
| GET | `/api/notices` | Notice list (sorted by priority, with content and popup flag) |
| GET | `/api/market/items?q=&sort=&before=&limit=` | Listing search, sort and pagination |
| POST | `/api/market/items/:id/buy` | Buy listing; requires `Idempotency-Key`, item enters delivery queue |
| GET | `/api/market/my/items` | Current player's listings |
| POST | `/api/market/items` | List an inventory item; online + `Idempotency-Key` required |
| POST | `/api/market/items/:id/offshelf` | Delist and return item; online + `Idempotency-Key` required |
| GET | `/api/market/inventory` | Listable inventory items; player must be online |
| GET | `/api/market/stores` | Store ranking snapshot |
| GET | `/api/market/stores/all` | All stores |
| GET | `/api/market/stores/:id/items` | Store detail and items |
| POST/DELETE | `/api/market/stores` | Create/dissolve store; online + `Idempotency-Key` required |
| POST | `/api/market/stores/items` | Upload store item; online + `Idempotency-Key` required |
| POST | `/api/market/stores/items/:id/offshelf` / `buy` | Delist/buy store item; online + `Idempotency-Key` required |
| GET/POST | `/api/market/stores/:id/reviews` | List approved reviews / add review; write requires online + `Idempotency-Key` |
| GET/POST | `/api/market/wanted` | Wanted list / create wanted; write requires online + `Idempotency-Key` |
| POST | `/api/market/wanted/:id/fill` / `cancel` | Fill/cancel wanted; online + `Idempotency-Key` required |
| GET/POST | `/api/market/auctions` | Auction list / create auction; write requires online + `Idempotency-Key` |
| POST | `/api/market/auctions/:id/bid` | Bid on auction; online + `Idempotency-Key` required |
| GET | `/api/market/quote?item=` | Item quote |
| GET | `/api/market/report?days=` | Market report with top volume/turnover |
| GET | `/api/chat/history?before=&limit=` | In-memory chat history (since startup) |
| POST | `/api/chat/messages` | Send global chat |
| GET | `/api/ranking/wealth` / `stores` | Wealth and store rankings |
| GET | `/api/admin/sessions` | Admin: list all web sessions |
| POST | `/api/admin/sessions/:id/revoke` | Admin: revoke one session and close its WebSocket |
| POST | `/api/admin/players/:uuid/revoke` | Admin: revoke all sessions of a player |
| GET | `/api/admin/audit?before=&limit=` | Admin: paginated audit log (newest first) |
| GET | `/api/ws` | WebSocket upgrade |

Error codes: `invalid_argument`(400), `payload_too_large`(413), `unauthorized`(401), `forbidden`(403), `module_disabled`(403), `not_found`(404), `player_offline`(409), `insufficient_balance`(409), `confirm_required`(409), `below_minimum`/`below_min_deposit`(409), `cooldown_active`/`daily_limit_exceeded`(429), `idempotency_conflict`(409), `rate_limited`(429), `muted`(409), `request_timeout`(504), `queue_full`(503), `delivery_unavailable`(503), `internal_error`(500).

## Balance and offline writes

- Online: available balance is the scoreboard value; offline: available balance is `wallet.balance`.
- `wallet.score` tracks net offline changes not yet merged into the scoreboard (positive credit, negative debit); `wallet.balance = scoreboard + wallet.score`.
- `PlayerJoin` settles `wallet.score` by sign and refreshes the snapshot; offline transfers adjust both `score` and `balance`.
- Web transfers reuse in-game risk controls (minimum, cooldown, daily limit, confirmation threshold, fee) and reverse the payer debit on failure.
- Web market purchase: validate listing → debit buyer → delete listing → credit seller (scoreboard when online, market `score` when offline) → publish `MarketItemSoldEvent`. The item is written with type `market_item` into the generic `PlayerDelivery` table in `market.db` (synced with `market.db`). Any subserver claims claimable records with `claimed_by/claimed_at` when the player joins (300-second claim timeout allows reassignment if a node fails) and removes the record after successful delivery; if the inventory is full the record stays with a notice.

## Idempotency

Transfers and purchases require `Idempotency-Key` (`[A-Za-z0-9_-]{8,64}`). State machine: absent → write `pending` and dispatch to the game thread; `completed` → replay cached response; `pending` → `409 idempotency_conflict` with `Retry-After: 1`. The game-thread closure writes the terminal state; failures delete the key to allow retries.

## WebSocket

- Handshake validates session, `Origin`, IP rate limit (6/min) and at most 2 connections per session.
- Downstream events: `chat.message`, `presence`, `wallet.transfer` (both parties only), `market.sold` (buyer and seller only), `delivery.queued` (self), `session.expired`.
- Each connection has a bounded outbound queue (64) drained by a single writer coroutine; slow connections and 90-second idle connections are closed; frames are capped at 4 KB.
- Clients only send `{"type":"ping"}`; the server replies with a `pong` event.

## Reverse proxy and security

- Listens on `127.0.0.1:8130` by default; terminate TLS with Caddy/Nginx. The module does not implement TLS itself.
- Preserve the original `Host` header or set `PublicUrl` (used for CSP `ws/wss` sources and Origin checks); keep `CookieSecure=true` under HTTPS.
- `X-Forwarded-For` is honored only when the direct peer is in `TrustedProxies`, using the rightmost non-trusted entry. Behind a reverse proxy, add the proxy address to `TrustedProxies` or all players share the proxy IP's rate-limit quota; `TrustedProxies` matches exact IPs.
- Startup logs security warnings for non-loopback listeners without `PublicUrl`, non-loopback listeners with `CookieSecure=false`, `http://` `PublicUrl` with `CookieSecure=true`, and a configured `PublicUrl` with empty `TrustedProxies`.
- Response headers include CSP (no `unsafe-inline`), `X-Content-Type-Options: nosniff`, `X-Frame-Options: DENY`, `Referrer-Policy: no-referrer`; `/api` is always `Cache-Control: no-store`.
- The frontend has no inline scripts, inline handlers or `style` attributes; all dynamic text is written as plain text.
- `web.db` is per-subserver and not part of `DatabaseSync`; on POSIX platforms startup restricts `web.db` and its WAL sidecar files to owner read/write, while Windows deployments should restrict access through directory ACLs.

## Data tables

`DataPath/web.db` (per-subserver, not synced by default):

| Table | Description |
| --- | --- |
| `WebBind` | One-time bind code digest, player, expiry, admin flag |
| `WebSession` | Session token digest, player, created/expired/last seen, admin flag |
| `WebIdempotency` | Idempotency key, action, state, cached response, TTL |
| `WebAudit` | Audit log: time, actor, action, target, detail |
| `WebBindAttempt` | Bind failure count, lock expiry and update time |

`DataPath/market.db` (synced via `data:market`):

| Table | Description |
| --- | --- |
| `PlayerDelivery` | Generic player-join delivery queue: `id, uuid, name, type, data, source, created_at, claimed_by, claimed_at` |

- The overview endpoint returns the current node id along with CPU/memory usage, uptime and online count (no cross-node delivery routing fields).
- Market purchases write `PlayerDelivery` entries (`type=market_item`, `data` is item SNBT, `source` is listing id) without depending on node presence or `web.db` sync; any node can claim and deliver on player join, using `claimed_by/claimed_at` plus timeout reassignment to avoid duplicates or stranded items.
- `TimerManager` purges expired bind codes, sessions, idempotency records and stale bind attempts every 5 minutes and disconnects WebSockets of expired sessions; audit logs are kept for 30 days.

## Tests

- `tests/server/modules/Plugins/WebStoreTest.cpp`: bind lifecycle, admin flag, session eviction/listing/revocation and purge, idempotency state machine, persistent bind attempts, audit log.
- `tests/server/modules/Plugins/PlayerDeliveryTest.cpp`: generic delivery queue ordering, claim deduplication, timeout reassignment and removal.
- `tests/server/modules/Plugins/WebAuthTest.cpp`: validation helpers, bind/session flow, admin bind, persistent lockout, Host/Origin checks.
- `tests/server/modules/Plugins/WebHubTest.cpp`: chat ring buffer, cursor pagination and broadcast events.
- `tests/server/modules/Plugins/WebStatusTest.cpp`: server status collection and boundary values.
- `tests/server/modules/Plugins/WebRateLimiterTest.cpp`: token bucket thresholds, time windows and LRU cap.
- `tests/server/modules/Plugins/WebDtoTest.cpp`: strict JSON field validation and error envelope serialization.
- `tests/server/modules/Plugins/WebDispatchTest.cpp`: game-thread timeout, stop completion and queue backpressure.
- `tests/server/modules/Plugins/WalletHeadlessTest.cpp`: offline balance invariants, transfer risk controls, ledger cursor.
- `tests/server/modules/Plugins/ChatHeadlessTest.cpp`: headless broadcast, event publication and mute rejection.
- `tests/server/modules/Plugins/MarketHeadlessTest.cpp`: listing pagination and headless purchase.
- `tests/server/modules/Plugins/wallet/WalletLedgerTest.cpp`: ledger page cursor and same-timestamp id ordering.
