(() => {
  'use strict';

  const $ = (sel, root = document) => root.querySelector(sel);
  const $$ = (sel, root = document) => Array.from(root.querySelectorAll(sel));
  const esc = (value) =>
    String(value ?? '').replace(
      /[&<>"']/g,
      (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c],
    );
  const icon = (name, cls = '') => `<svg class="ico ${cls}"><use href="#i-${name}"/></svg>`;
  const glyph = (name) => `<svg class="ico"><use href="#g-${name}"/></svg>`;

  const state = {
    lang: 'zh_CN',
    dict: {},
    locales: {},
    session: null,
    page: 'overview',
    online: 0,
    onlineNames: [],
    overview: null,
    ledger: [],
    ledgerCursor: '',
    ledgerHasMore: false,
    ledgerFilter: 'all',
    marketTab: 'items',
    marketItems: [],
    marketCursor: '',
    marketHasMore: false,
    marketQuery: '',
    marketSort: 'new',
    marketSeq: 0,
    marketStores: [],
    marketStoreDetail: null,
    marketStoreReviews: [],
    marketQuote: null,
    marketReport: null,
    chat: [],
    chatBefore: '',
    chatHasMore: false,
    notices: [],
    wealthRanking: [],
    storeRanking: [],
    rankTab: 'wealth',
    adminSessions: [],
    adminAudit: [],
    adminAuditCursor: '',
    adminAuditHasMore: false,
    notify: true,
    syncTip: true,
    ws: null,
    wsPing: null,
    wsRetry: 0,
    wsClosedByUser: false,
  };

  const locale = () => state.lang.replace('_', '-');
  const t = (key, ...args) => {
    let text = state.dict[key] ?? key;
    args.forEach((value, index) => {
      text = text.replaceAll(`{${index}}`, String(value));
    });
    return text;
  };
  const errorText = (err) => {
    const code = err && err.code ? err.code : 'unknown';
    const key = `error.${code}`;
    if (state.dict[key]) return state.dict[key];
    return (err && err.message) || t('error.unknown');
  };
  const intFmt = (value) =>
    new Intl.NumberFormat(locale(), { maximumFractionDigits: 0 }).format(Number(value || 0));
  const money = (value) =>
    new Intl.NumberFormat(locale(), { minimumFractionDigits: 2, maximumFractionDigits: 2 }).format(
      Number(value || 0),
    );
  const percent = (rate) =>
    `${new Intl.NumberFormat(locale(), { maximumFractionDigits: 4 }).format(Number(rate || 0) * 100)}%`;
  const timeShort = (ms) =>
    new Intl.DateTimeFormat(locale(), { hour: '2-digit', minute: '2-digit' }).format(new Date(Number(ms || 0)));
  const dateTime = (seconds) =>
    new Intl.DateTimeFormat(locale(), {
      year: 'numeric',
      month: 'short',
      day: 'numeric',
      hour: '2-digit',
      minute: '2-digit',
    }).format(new Date(Number(seconds || 0) * 1000));
  const dayStart = (date) => new Date(date.getFullYear(), date.getMonth(), date.getDate()).getTime();
  const timeLabel = (seconds) => {
    const date = new Date(Number(seconds || 0) * 1000);
    const diff = Math.round((dayStart(new Date()) - dayStart(date)) / 86400000);
    if (diff === 0) return `${t('common.today')} ${timeShort(date.getTime())}`;
    if (diff === 1) return `${t('common.yesterday')} ${timeShort(date.getTime())}`;
    return dateTime(seconds);
  };
  const formatMb = (mb) => {
    const value = Number(mb || 0);
    if (value >= 1024) return `${(value / 1024).toFixed(1)} GB`;
    return `${value.toFixed(0)} MB`;
  };
  const formatUptime = (seconds) => {
    let total = Math.max(0, Math.floor(Number(seconds || 0)));
    const days = Math.floor(total / 86400);
    total %= 86400;
    const hours = Math.floor(total / 3600);
    total %= 3600;
    const minutes = Math.floor(total / 60);
    if (days > 0) return `${days}d ${hours}h`;
    if (hours > 0) return `${hours}h ${minutes}m`;
    return `${minutes}m`;
  };
  const colorClass = (name) => {
    let hash = 0;
    for (const ch of String(name || '?')) hash = (hash * 31 + ch.codePointAt(0)) >>> 0;
    return `c${hash % 7}`;
  };
  const avatar = (name, size = '') =>
    `<span class="avatar ${size} ${colorClass(name)}">${esc(
      String(name || '?')
        .slice(0, 1)
        .toUpperCase(),
    )}</span>`;
  const idemKey = () => {
    const bytes = new Uint8Array(16);
    crypto.getRandomValues(bytes);
    return Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
  };
  const config = () => (state.session && state.session.config) || {};
  const modules = () => (state.session && state.session.modules) || {};
  const parseAmount = (value) => {
    const raw = String(value ?? '').replace(/[,\s¥￥]/g, '');
    if (!/^\d+$/.test(raw)) return NaN;
    return Number(raw);
  };
  const greetingKey = () => {
    const hour = new Date().getHours();
    if (hour < 5) return 'greeting.night';
    if (hour < 11) return 'greeting.morning';
    if (hour < 13) return 'greeting.noon';
    if (hour < 18) return 'greeting.afternoon';
    return 'greeting.evening';
  };
  const dateLabel = () =>
    new Intl.DateTimeFormat(locale(), { month: 'long', day: 'numeric', weekday: 'long' }).format(new Date());

  async function api(path, options = {}) {
    const init = { method: options.method || 'GET', credentials: 'same-origin', headers: { 'X-LOI-Client': 'web' } };
    if (options.headers) Object.assign(init.headers, options.headers);
    if (options.body !== undefined) {
      init.headers['Content-Type'] = 'application/json';
      init.body = JSON.stringify(options.body);
    }
    let response;
    try {
      response = await fetch(path, init);
    } catch (err) {
      throw { code: 'network', status: 0, message: String(err) };
    }
    let payload = null;
    try {
      payload = await response.json();
    } catch (err) {
      payload = null;
    }
    if (response.status === 401) {
      if (state.session && !options.noAuthRedirect) expireSession();
      throw { code: 'unauthorized', status: 401 };
    }
    if (!response.ok || !payload || payload.ok === false) {
      const error = payload && payload.error ? payload.error : {};
      throw { code: error.code || 'internal_error', message: error.message || '', status: response.status };
    }
    return payload.data;
  }

  function toast(message, tone = '') {
    const root = $('#toast-root');
    if (!root) return;
    const node = document.createElement('div');
    node.className = `toast ${tone}`.trim();
    node.innerHTML = `${icon(tone === 'err' ? 'close' : 'check')}<span></span>`;
    const text = node.querySelector('span');
    if (text) text.textContent = message;
    root.appendChild(node);
    setTimeout(() => {
      node.classList.add('out');
      setTimeout(() => node.remove(), 220);
    }, 3000);
  }

  let modalCleanup = null;

  function closeModal() {
    if (!modalCleanup) return;
    const cleanup = modalCleanup;
    modalCleanup = null;
    cleanup();
  }

  function showModal({ title, desc = '', body = '', actions = [] }) {
    closeModal();
    const root = $('#modal-root');
    if (!root) return null;
    const overlay = document.createElement('div');
    overlay.className = 'overlay';
    const modal = document.createElement('div');
    modal.className = 'modal';
    modal.setAttribute('role', 'dialog');
    modal.setAttribute('aria-modal', 'true');
    const heading = document.createElement('h3');
    heading.className = 'modal-title';
    heading.textContent = title || '';
    modal.appendChild(heading);
    if (desc) {
      const paragraph = document.createElement('p');
      paragraph.className = 'modal-desc';
      paragraph.textContent = desc;
      modal.appendChild(paragraph);
    }
    if (body) {
      const wrapper = document.createElement('div');
      wrapper.className = 'modal-body';
      wrapper.innerHTML = body;
      modal.appendChild(wrapper);
    }
    const actionBar = document.createElement('div');
    actionBar.className = 'modal-actions';
    let busy = false;
    const buttons = actions.map((action) => {
      const button = document.createElement('button');
      button.type = 'button';
      button.className = `btn ${action.cls || 'btn-ghost'}`;
      button.textContent = action.label || '';
      button.addEventListener('click', async () => {
        if (busy) return;
        if (!action.onClick) {
          closeModal();
          return;
        }
        busy = true;
        const labels = buttons.map((node) => node.textContent);
        buttons.forEach((node) => {
          node.disabled = true;
        });
        button.textContent = action.pendingLabel || t('common.loading');
        let keep = false;
        try {
          keep = (await action.onClick()) === false;
        } catch (err) {
          toast(errorText(err), 'err');
          keep = true;
        }
        if (keep) {
          busy = false;
          buttons.forEach((node, index) => {
            node.disabled = false;
            node.textContent = labels[index];
          });
          return;
        }
        closeModal();
      });
      actionBar.appendChild(button);
      return button;
    });
    modal.appendChild(actionBar);
    overlay.appendChild(modal);
    root.textContent = '';
    root.appendChild(overlay);
    const onKey = (event) => {
      if (event.key === 'Escape') closeModal();
    };
    overlay.addEventListener('click', (event) => {
      if (event.target === overlay) closeModal();
    });
    document.addEventListener('keydown', onKey);
    modalCleanup = () => {
      document.removeEventListener('keydown', onKey);
      root.textContent = '';
    };
    return root;
  }

  function confirmDialog({ title, desc = '', confirmLabel, danger = false, onConfirm }) {
    return showModal({
      title,
      desc,
      actions: [
        { id: 'cancel', label: t('common.cancel'), cls: 'btn-ghost' },
        {
          id: 'ok',
          label: confirmLabel || t('common.confirm'),
          cls: danger ? 'btn-danger' : 'btn-primary',
          onClick: onConfirm,
        },
      ],
    });
  }

  function pageHead(title, sub, aside = '', asideId = '') {
    const asideHtml = aside
      ? `<span class="page-aside"${asideId ? ` id="${esc(asideId)}"` : ''}>${esc(aside)}</span>`
      : '';
    return `<div class="page-head"><div><h1 class="page-title">${esc(title)}</h1><p class="page-sub">${esc(sub)}</p></div>${asideHtml}</div>`;
  }

  function applyStaticI18n() {
    document.documentElement.lang = locale();
    $$('[data-i18n]').forEach((node) => {
      node.textContent = t(node.dataset.i18n);
    });
    const bindTitle = $('#bind-title');
    if (bindTitle) bindTitle.textContent = t('bind.title');
    const bindDesc = $('#bind-desc');
    if (bindDesc) bindDesc.textContent = t('bind.desc');
    const bindHint = $('#bind-hint');
    if (bindHint) bindHint.textContent = t('bind.hint');
    const bindSubmit = $('#bind-submit');
    if (bindSubmit) bindSubmit.textContent = t('bind.submit');
    const brandSub = $('#brand-sub');
    if (brandSub) brandSub.textContent = t('brand.sub');
    const quick = $('#quick-transfer-label');
    if (quick) quick.textContent = t('nav.quickTransfer');
    $$('.code-box').forEach((box, index) => box.setAttribute('aria-label', t('bind.codeLabel', index + 1)));
    document.title = t('app.title');
    updateTopbar();
  }

  function updateTopbar() {
    const count = $('#online-count');
    if (count) count.textContent = String(state.online || 0);
    const crumb = $('#crumb');
    if (crumb && state.page) crumb.textContent = t(`nav.${state.page}`);
    if (state.session) {
      const name = state.session.player.name;
      const sideAvatar = $('#side-avatar');
      if (sideAvatar) {
        sideAvatar.textContent = name.slice(0, 1).toUpperCase();
        sideAvatar.className = `avatar ${colorClass(name)}`;
      }
      const sideName = $('#side-name');
      if (sideName) sideName.textContent = name;
      const sideState = $('#side-state');
      if (sideState) sideState.textContent = t(state.session.online ? 'settings.online' : 'settings.offline');
      const dot = $('#side-dot');
      if (dot) dot.classList.toggle('away', !state.session.online);
    }
  }

  async function loadDict(lang) {
    try {
      const data = await api(`/api/i18n/${encodeURIComponent(lang)}`, { noAuthRedirect: true });
      state.lang = data.locale || lang;
      state.locales = data.locales || {};
      state.dict = data.messages || {};
    } catch (err) {
      state.dict = {};
    }
  }

  function showBind(errorKey = '') {
    const shell = $('#shell');
    const bind = $('#bind');
    if (shell) shell.hidden = true;
    if (bind) bind.hidden = false;
    $$('.code-box').forEach((box) => {
      box.value = '';
      box.classList.remove('filled');
    });
    const error = $('#bind-error');
    if (error) error.textContent = errorKey ? t(errorKey) : '';
    const button = $('#bind-submit');
    if (button) {
      button.disabled = false;
      button.textContent = t('bind.submit');
    }
    const first = $('.code-box');
    if (first) first.focus();
  }

  function resetSessionState() {
    state.overview = null;
    state.ledger = [];
    state.ledgerCursor = '';
    state.ledgerHasMore = false;
    state.marketItems = [];
    state.marketCursor = '';
    state.marketHasMore = false;
    state.marketStores = [];
    state.marketStoreDetail = null;
    state.marketStoreReviews = [];
    state.marketQuote = null;
    state.marketReport = null;
    state.chat = [];
    state.chatBefore = '';
    state.chatHasMore = false;
    state.notices = [];
    state.wealthRanking = [];
    state.storeRanking = [];
    state.adminSessions = [];
    state.adminAudit = [];
    state.adminAuditCursor = '';
    state.adminAuditHasMore = false;
  }

  function allowedPages() {
    const mods = modules();
    return {
      overview: true,
      wallet: !!mods.wallet,
      market: !!mods.market,
      chat: !!mods.chat,
      notices: !!mods.notice,
      ranking: true,
      admin: !!(state.session && state.session.admin),
      settings: true,
    };
  }

  function updateNav() {
    const allowed = allowedPages();
    $$('#nav .nav-item').forEach((node) => {
      node.hidden = !allowed[node.dataset.page];
    });
    const quick = $('[data-action="quick-transfer"]');
    if (quick) quick.hidden = !modules().transfer;
  }

  function enterApp() {
    const bind = $('#bind');
    const shell = $('#shell');
    if (bind) bind.hidden = true;
    if (shell) shell.hidden = false;
    applyStaticI18n();
    updateNav();
    connectWs();
    loadOverviewQuietly();
    const requested = location.hash.replace(/^#\//, '');
    navigate(allowedPages()[requested] ? requested : 'overview');
  }

  function navigate(page) {
    const allowed = allowedPages();
    if (!allowed[page]) page = 'overview';
    state.page = page;
    $$('#nav .nav-item').forEach((node) => node.classList.toggle('active', node.dataset.page === page));
    const nav = $('#nav');
    const active = $('#nav .nav-item.active');
    if (nav && active) {
      const navRect = nav.getBoundingClientRect();
      const itemRect = active.getBoundingClientRect();
      if (itemRect.left < navRect.left || itemRect.right > navRect.right)
        nav.scrollLeft += itemRect.left + itemRect.width / 2 - (navRect.left + navRect.width / 2);
    }
    if (location.hash !== `#/${page}`) history.replaceState(null, '', `#/${page}`);
    updateTopbar();
    const view = $('#view');
    if (!view) return;
    view.innerHTML = `<div class="card"><div class="empty">${esc(t('common.loading'))}</div></div>`;
    const pages = {
      overview: renderOverview,
      wallet: renderWallet,
      market: renderMarket,
      chat: renderChat,
      notices: renderNotices,
      ranking: renderRanking,
      admin: renderAdmin,
      settings: renderSettings,
    };
    const render = pages[page] || renderOverview;
    Promise.resolve(render()).catch((err) => {
      if (state.page === page) view.innerHTML = `<div class="card"><div class="empty">${esc(errorText(err))}</div></div>`;
    });
  }

  function glyphFor(name) {
    const text = String(name || '').toLowerCase();
    if (text.includes('苹果') || text.includes('apple')) return 'apple';
    if (text.includes('锭') || text.includes('ingot')) return 'ingot';
    if (text.includes('鞘翅') || text.includes('elytra') || text.includes('wing')) return 'wing';
    if (text.includes('信标') || text.includes('beacon')) return 'beacon';
    if (text.includes('图腾') || text.includes('totem')) return 'totem';
    if (text.includes('书') || text.includes('book')) return 'book';
    if (text.includes('小麦') || text.includes('wheat')) return 'wheat';
    if (text.includes('药水') || text.includes('potion')) return 'potion';
    if (text.includes('绿宝石') || text.includes('emerald')) return 'emerald';
    return 'gem';
  }

  const TINTS = {
    gem: 'blue',
    apple: 'amber',
    ingot: 'gray',
    wing: 'violet',
    beacon: 'cyan',
    totem: 'green',
    book: 'pink',
    wheat: 'amber',
    potion: 'red',
    emerald: 'green',
  };

  function tileHtml(name) {
    const glyphName = glyphFor(name);
    return `<span class="item-tile t-${TINTS[glyphName] || 'blue'}">${glyph(glyphName)}</span>`;
  }

  function statCardsHtml(data) {
    const bank = data.bank || {};
    const principal = Number(bank.principal || 0);
    const interest = Number(bank.interest || 0);
    const rank = Number(data.rank || 0);
    const total = Number(data.rankTotal || 0);
    return `<article class="card stat">
<div class="stat-label">${icon('wallet')}${esc(t('overview.balance'))}</div>
<div class="stat-value"><span class="cur">¥</span>${esc(money(data.balance))}</div>
<div class="stat-foot">${esc(t('overview.balanceFoot'))}</div>
</article>
<article class="card stat">
<div class="stat-label">${icon('bank')}${esc(t('overview.bank'))}</div>
<div class="stat-value"><span class="cur">¥</span>${esc(money(principal + interest))}</div>
<div class="stat-foot">${esc(t('overview.principal', money(principal)))} · ${esc(t('overview.interest', money(interest)))}</div>
</article>
<article class="card stat">
<div class="stat-label">${icon('rank')}${esc(t('overview.rank'))}</div>
<div class="stat-value">#${esc(rank > 0 ? rank : '-')}<span class="unit">/ ${esc(total)}</span></div>
<div class="stat-foot">${esc(t('overview.rankOf', rank > 0 ? rank : '-', total))}</div>
</article>`;
  }

  function serverCardHtml(server) {
    const nodeId = Number(server.nodeId || 0);
    return `<section class="card server-card">
<div class="card-head">
<div><h2 class="card-title">${esc(t('overview.server'))}</h2><p class="card-sub">${esc(t('overview.serverSub', nodeId))}</p></div>
<span class="tag ${server.syncEnabled ? 'tag-green' : 'tag-gray'}">${esc(t(server.syncEnabled ? 'overview.syncOn' : 'overview.syncOff'))}</span>
</div>
<div class="card-body server-grid">
<div class="server-metric"><span class="server-label">${esc(t('overview.cpu'))}</span><b>${esc((Number(server.cpuPercent) || 0).toFixed(1))}%</b></div>
<div class="server-metric"><span class="server-label">${esc(t('overview.memory'))}</span><b>${esc((Number(server.memoryPercent) || 0).toFixed(1))}%</b><span class="server-sub">${esc(formatMb(server.memoryUsedMb))} / ${esc(formatMb(server.memoryTotalMb))}</span></div>
<div class="server-metric"><span class="server-label">${esc(t('overview.uptime'))}</span><b>${esc(formatUptime(server.uptimeSeconds))}</b></div>
<div class="server-metric"><span class="server-label">${esc(t('overview.node'))}</span><b>#${esc(nodeId || '-')}</b></div>
</div>
</section>`;
  }

  function updateOnlineCard() {
    const list = $('#overview-online-list');
    if (!list) return;
    const sub = $('#overview-online-sub');
    if (sub) sub.textContent = t('overview.onlineSub', state.online);
    const names = state.onlineNames.slice(0, 6);
    list.innerHTML = names.length
      ? names
          .map((name) => `<div class="online-row">${avatar(name, 'sm')}<span class="online-name">${esc(name)}</span></div>`)
          .join('')
      : `<div class="empty">${esc(t('chat.onlineEmpty'))}</div>`;
    const more = $('#overview-online-more');
    if (more) {
      const show = state.onlineNames.length > 6 && modules().chat;
      more.hidden = !show;
      more.innerHTML = show
        ? `<a class="card-link" href="#/chat">${esc(t('overview.onlineMore', state.onlineNames.length))}${icon('chevron')}</a>`
        : '';
    }
  }

  function ledgerTitle(entry) {
    if (entry.type === 'transfer') {
      return entry.direction === 'out'
        ? t('ledger.transferOut', entry.toName || entry.toUuid || '-')
        : t('ledger.transferIn', entry.fromName || entry.fromUuid || '-');
    }
    if (entry.type === 'bank_deposit') return t('ledger.bankDeposit');
    if (entry.type === 'bank_withdraw') return t('ledger.bankWithdraw');
    if (entry.type === 'bank_interest') return t('ledger.bankInterest');
    if (entry.type && entry.type.startsWith('redenvelope')) return t('ledger.redEnvelope');
    if (entry.type === 'market' || entry.type === 'market_buy' || entry.type === 'market_sell') return t('ledger.market');
    if (entry.type === 'fee') return t('ledger.feeTitle');
    return t('ledger.unknown');
  }

  function ledgerKind(entry) {
    if (entry.type === 'transfer') return 'transfer';
    if (entry.type === 'bank_deposit' || entry.type === 'bank_withdraw') return 'bank';
    if (entry.type === 'bank_interest') return 'interest';
    if (entry.type && entry.type.startsWith('redenvelope')) return 'rede';
    if (entry.type === 'market' || entry.type === 'market_buy' || entry.type === 'market_sell') return 'market';
    if (entry.type === 'fee') return 'fee';
    return 'other';
  }

  function ledgerSigned(entry) {
    const outgoing = entry.direction === 'out';
    if (entry.type === 'transfer') return outgoing ? -(entry.amount + (entry.fee || 0)) : entry.amount;
    if (entry.type === 'bank_deposit' || entry.type === 'bank_withdraw') return outgoing ? -entry.amount : entry.amount;
    if (entry.type === 'bank_interest') return entry.amount - (entry.fee || 0);
    return outgoing ? -entry.amount : entry.amount;
  }

  function ledgerNote(entry) {
    if (!(entry.fee > 0)) return '';
    if (entry.type === 'transfer' && entry.direction !== 'out') return '';
    if (entry.type === 'bank_interest') return t('ledger.tax', money(entry.fee));
    return t('ledger.fee', money(entry.fee));
  }

  function ledgerRow(entry) {
    const kind = ledgerKind(entry);
    const signed = ledgerSigned(entry);
    const tone = kind === 'transfer' ? (signed >= 0 ? 'in' : 'out') : kind;
    const tint = { in: 'blue', out: 'gray', market: 'amber', interest: 'green', bank: 'cyan', rede: 'amber', other: 'gray' }[tone] || 'gray';
    const iconName = { in: 'in', out: 'out', market: 'bag', interest: 'trend', bank: 'bank', rede: 'star', other: 'clock' }[tone] || 'clock';
    const meta = [timeLabel(entry.time)];
    const note = ledgerNote(entry);
    if (note) meta.push(note);
    return `<div class="ledger-row">
<span class="ticon ${tint}">${icon(iconName)}</span>
<div class="ledger-main">
<div class="ledger-title">${esc(ledgerTitle(entry))}</div>
<div class="ledger-meta">${esc(meta.join(' · '))}</div>
</div>
<span class="amount ${signed >= 0 ? 'plus' : 'minus'}">${signed >= 0 ? '+' : '−'}${esc(money(Math.abs(signed)))}</span>
</div>`;
  }

  function ledgerTableRow(entry) {
    const kind = ledgerKind(entry);
    const signed = ledgerSigned(entry);
    const note = ledgerNote(entry);
    return `<div class="ledger-table-row">
<span class="time">${esc(timeLabel(entry.time))}</span>
<span class="kind k-${kind}"><i></i>${esc(t(`ledger.kind.${kind}`))}</span>
<div class="detail"><b>${esc(ledgerTitle(entry))}</b>${note ? `<span>${esc(note)}</span>` : ''}</div>
<span class="amount ${signed >= 0 ? 'plus' : 'minus'}">${signed >= 0 ? '+' : '−'}${esc(money(Math.abs(signed)))}</span>
</div>`;
  }

  function filteredLedger() {
    if (state.ledgerFilter === 'all') return state.ledger;
    return state.ledger.filter((entry) => ledgerKind(entry) === state.ledgerFilter);
  }

  function transferFormHtml(prefix, options = {}) {
    const cfg = config();
    const feePct = percent(cfg.exchangeRate);
    const chips = options.chips
      ? `<div class="chips">${[100, 500, 1000, 2000]
          .map((value) => `<button class="chip" type="button" data-amount="${value}">¥${esc(intFmt(value))}</button>`)
          .join('')}</div>`
      : '';
    const note = options.note
      ? `<div class="field">
<label class="field-label" for="${prefix}-note">${esc(t('wallet.note'))} <span class="hint">${esc(t('wallet.noteHint'))}</span></label>
<div class="input-wrap"><input class="input" id="${prefix}-note" name="note" type="text" maxlength="64" autocomplete="off" placeholder="${esc(t('wallet.notePlaceholder'))}"></div>
</div>`
      : '';
    const summary = options.summary
      ? `<div class="summary">
<div class="summary-row"><span>${esc(t('wallet.feeLine', feePct))}</span><b data-fee>¥${esc(money(0))}</b></div>
<div class="summary-row total"><span>${esc(t('wallet.receiveLine'))}</span><b data-total>¥${esc(money(0))}</b></div>
</div>`
      : '';
    return `<form class="card-body stack" id="${prefix}-form" novalidate>
<div class="field">
<label class="field-label" for="${prefix}-target">${esc(t('wallet.target'))}</label>
<div class="input-wrap">${icon('search', 'input-lead')}<input class="input has-lead" id="${prefix}-target" name="target" type="text" maxlength="32" autocomplete="off" spellcheck="false" placeholder="${esc(t('wallet.targetPlaceholder'))}"></div>
</div>
<div class="field">
<label class="field-label" for="${prefix}-amount">${esc(t('wallet.amount'))} <span class="hint">${esc(t('wallet.feeRate', feePct))}</span></label>
<div class="input-wrap"><span class="input-cur">¥</span><input class="input has-cur has-trail" id="${prefix}-amount" name="amount" type="text" inputmode="numeric" autocomplete="off" placeholder="${esc(t('wallet.amountPlaceholder'))}"><button class="input-trail" type="button" data-amount="all">${esc(t('wallet.all'))}</button></div>
${chips}
</div>
${note}
${summary}
<p class="field-error" data-error role="alert"></p>
<button class="btn btn-primary btn-block" type="submit">${esc(t('wallet.submit'))}</button>
</form>`;
  }

  function wireTransferForm(form, prefix) {
    if (!form) return;
    const target = form.querySelector('[name="target"]');
    const amount = form.querySelector('[name="amount"]');
    const note = form.querySelector('[name="note"]');
    const err = form.querySelector('[data-error]');
    const feeEl = form.querySelector('[data-fee]');
    const totalEl = form.querySelector('[data-total]');
    const cfg = config();
    const rate = Math.min(1, Math.max(0, Number(cfg.exchangeRate || 0)));
    const minAmount = Math.max(1, Number(cfg.transferMinAmount || 1));
    const threshold = Math.max(0, Number(cfg.transferConfirmThreshold || 0));
    const clearError = () => {
      if (target) target.classList.remove('invalid');
      if (amount) amount.classList.remove('invalid');
      if (err) err.textContent = '';
    };
    const feeFor = (value) => {
      const received = Math.max(0, Math.floor(value * (1 - rate)));
      return { received, fee: Math.max(0, value - received) };
    };
    const updateSummary = () => {
      if (!feeEl || !totalEl) return;
      const value = parseAmount(amount ? amount.value : '');
      const valid = Number.isFinite(value) && value > 0 ? value : 0;
      const { received, fee } = feeFor(valid);
      feeEl.textContent = `¥${money(fee)}`;
      totalEl.textContent = `¥${money(received)}`;
    };
    if (target) target.addEventListener('input', clearError);
    if (amount) amount.addEventListener('input', () => {
      clearError();
      updateSummary();
    });
    form.querySelectorAll('[data-amount]').forEach((chip) => {
      chip.addEventListener('click', () => {
        if (!amount) return;
        const raw = chip.dataset.amount;
        amount.value = raw === 'all' ? String(Math.max(0, Math.floor(Number(state.overview ? state.overview.balance : 0)))) : raw;
        clearError();
        updateSummary();
        amount.focus();
      });
    });
    updateSummary();
    form.addEventListener('submit', (event) => {
      event.preventDefault();
      clearError();
      if (!target || !amount) return;
      const targetName = target.value.trim();
      if (!targetName) {
        target.classList.add('invalid');
        if (err) err.textContent = t('wallet.invalidTarget');
        target.focus();
        return;
      }
      if (state.session && targetName.toLowerCase() === state.session.player.name.toLowerCase()) {
        target.classList.add('invalid');
        if (err) err.textContent = t('wallet.selfTransfer');
        target.focus();
        return;
      }
      const value = parseAmount(amount.value);
      if (!Number.isFinite(value) || value < 1 || value > 999999999) {
        amount.classList.add('invalid');
        if (err) err.textContent = t('wallet.invalidAmount');
        amount.focus();
        return;
      }
      if (value < minAmount) {
        amount.classList.add('invalid');
        if (err) err.textContent = t('wallet.belowMin', money(minAmount));
        amount.focus();
        return;
      }
      if (!form.dataset.idem) form.dataset.idem = idemKey();
      const payload = { target: targetName, amount: value, note: note ? note.value.trim() : '' };
      if (threshold > 0 && value > threshold) {
        openTransferConfirm({ ...payload, key: form.dataset.idem, form, errEl: err });
        return;
      }
      submitTransfer({ ...payload, confirmed: false, key: form.dataset.idem, form, errEl: err });
    });
  }

  function openTransferConfirm({ target, amount, note = '', key, form, errEl }) {
    const cfg = config();
    const rate = Math.min(1, Math.max(0, Number(cfg.exchangeRate || 0)));
    const threshold = Math.max(0, Number(cfg.transferConfirmThreshold || 0));
    const received = Math.max(0, Math.floor(amount * (1 - rate)));
    const fee = Math.max(0, amount - received);
    const body = `<div class="kv-list">
<div class="kv"><span>${esc(t('wallet.target'))}</span><b>${avatar(target, 'sm')}${esc(target)}</b></div>
<div class="kv"><span>${esc(t('wallet.amount'))}</span><b>¥${esc(money(amount))}</b></div>
<div class="kv"><span>${esc(t('wallet.feeLine', percent(cfg.exchangeRate)))}</span><b>¥${esc(money(fee))}</b></div>
${note ? `<div class="kv"><span>${esc(t('wallet.note'))}</span><b>${esc(note)}</b></div>` : ''}
<div class="kv total"><span>${esc(t('wallet.receiveLine'))}</span><b>¥${esc(money(received))}</b></div>
</div>
${threshold > 0 && amount > threshold ? `<div class="callout">${icon('shield')}<span>${esc(t('wallet.confirmWarning', intFmt(threshold)))}</span></div>` : ''}`;
    showModal({
      title: t('wallet.confirmTitle'),
      desc: t('wallet.confirmDesc'),
      body,
      actions: [
        { id: 'cancel', label: t('common.cancel'), cls: 'btn-ghost' },
        {
          id: 'ok',
          label: t('wallet.confirmOk'),
          cls: 'btn-primary',
          pendingLabel: t('wallet.confirmPending'),
          onClick: () => submitTransfer({ target, amount, note, confirmed: true, key, form, errEl }),
        },
      ],
    });
  }

  async function submitTransfer({ target, amount, note, confirmed, key, form, errEl }) {
    if (errEl) errEl.textContent = '';
    try {
      await api('/api/wallet/transfer', {
        method: 'POST',
        headers: { 'Idempotency-Key': key },
        body: { target, amount, note, confirmed },
      });
      if (form) {
        delete form.dataset.idem;
        form.reset();
      }
      toast(t('wallet.success'), 'ok');
      await refreshAfterAction();
      return true;
    } catch (err) {
      if (err.code === 'confirm_required' && !confirmed) {
        openTransferConfirm({ target, amount, note, key, form, errEl });
        return false;
      }
      if (err.code !== 'idempotency_conflict' && err.code !== 'request_timeout' && err.code !== 'network') {
        if (form) delete form.dataset.idem;
      }
      if (errEl) errEl.textContent = errorText(err);
      else toast(errorText(err), 'err');
      return false;
    }
  }

  async function loadOverviewQuietly() {
    try {
      const data = await api('/api/overview');
      if (!state.session) return null;
      state.overview = data;
      state.online = data.online || 0;
      updateTopbar();
      return data;
    } catch (err) {
      return null;
    }
  }

  async function refreshAfterAction() {
    await loadOverviewQuietly();
    if (!state.session) return;
    if (state.page === 'overview') await renderOverview();
    else if (state.page === 'wallet') await renderWallet();
  }

  async function renderOverview() {
    if (!state.session) return;
    const view = $('#view');
    try {
      const data = await api('/api/overview');
      if (!state.session || state.page !== 'overview') return;
      state.overview = data;
      state.online = data.online || 0;
      updateTopbar();
      const mods = modules();
      const recent = (data.recentLedger || []).length
        ? data.recentLedger.map((entry) => ledgerRow(entry)).join('')
        : `<div class="empty">${esc(t('overview.noRecent'))}</div>`;
      const quick = mods.transfer
        ? `<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('wallet.transfer'))}</h2><p class="card-sub">${esc(t('overview.quickDesc'))}</p></div></div>
${transferFormHtml('ov', { summary: true })}
</section>`
        : '';
      const onlineLink = mods.chat
        ? `<a class="card-link" href="#/chat">${esc(t('overview.toChat'))}${icon('chevron')}</a>`
        : '';
      view.innerHTML = `${pageHead(
        t('overview.greet', t(greetingKey()), state.session.player.name),
        t('overview.sub'),
        dateLabel(),
      )}
<div class="stack">
<section class="stat-grid">${statCardsHtml(data)}</section>
${serverCardHtml(data.server || {})}
<div class="two-col">
<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('overview.recent'))}</h2><p class="card-sub">${esc(t('overview.recentSub'))}</p></div><a class="card-link" href="#/wallet">${esc(t('overview.viewAll'))}${icon('chevron')}</a></div>
<div class="ledger">${recent}</div>
</section>
<div class="stack">
${quick}
<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('overview.online'))}</h2><p class="card-sub" id="overview-online-sub"></p></div>${onlineLink}</div>
<div class="online-list" id="overview-online-list"></div>
<div class="online-more" id="overview-online-more" hidden></div>
</section>
</div>
</div>
</div>`;
      updateOnlineCard();
      wireTransferForm($('#ov-form'), 'ov');
    } catch (err) {
      if (!state.session || state.page !== 'overview') return;
      view.innerHTML = `<div class="card"><div class="empty">${esc(errorText(err))}</div></div>`;
    }
  }

  async function renderWallet() {
    if (!state.session) return;
    const view = $('#view');
    if (!state.overview) await loadOverviewQuietly();
    if (!state.session || state.page !== 'wallet') return;
    if (!state.overview) {
      view.innerHTML = `<div class="card"><div class="empty">${esc(t('error.unknown'))}</div></div>`;
      return;
    }
    const data = state.overview;
    const mods = modules();
    const cfg = config();
    const session = state.session;
    const bank = data.bank || {};
    const principal = Number(bank.principal || 0);
    const interest = Number(bank.interest || 0);
    const bankTotal = principal + interest;
    const bankSide = mods.bank
      ? `<div class="hero-stat"><span>${esc(t('wallet.bankPrincipal'))}</span><b>¥${esc(money(principal))}</b></div>
<div class="hero-stat"><span>${esc(t('wallet.bankInterest'))}</span><b>¥${esc(money(interest))}</b></div>
<div class="hero-stat"><span>${esc(t('wallet.bankRate'))}</span><b>${esc(percent(cfg.bankDailyRate))}</b></div>`
      : '';
    const heroActions = mods.bank
      ? `<div class="hero-actions">
<button class="hero-btn" type="button" data-action="bank-deposit">${icon('in')}${esc(t('wallet.deposit'))}</button>
<button class="hero-btn" type="button" data-action="bank-withdraw">${icon('out')}${esc(t('wallet.withdraw'))}</button>
</div>`
      : '';
    const hero = `<section class="hero">
<div class="hero-main">
<div class="hero-label">${icon('wallet')}${esc(t('wallet.available'))}</div>
<div class="hero-value"><span class="cur">¥</span>${esc(money(data.balance))}</div>
${heroActions}
</div>
${mods.bank ? `<div class="hero-side">${bankSide}</div>` : ''}
</section>`;
    const transfer = mods.transfer
      ? `<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('wallet.transfer'))}</h2><p class="card-sub">${esc(t('wallet.transferDesc'))}</p></div></div>
${transferFormHtml('wl', { note: true, chips: true, summary: true })}
</section>`
      : `<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('wallet.transfer'))}</h2><p class="card-sub">${esc(t('wallet.transferDesc'))}</p></div></div>
<div class="card-body"><div class="hint">${esc(t('error.module_disabled'))}</div></div>
</section>`;
    const bankCard = mods.bank
      ? `<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('wallet.bank'))}</h2><p class="card-sub">${esc(t('wallet.bankDesc'))}</p></div></div>
<div class="card-body">
<div class="kv-list">
<div class="kv"><span>${esc(t('wallet.principal'))}</span><b>¥${esc(money(principal))}</b></div>
<div class="kv"><span>${esc(t('wallet.interest'))}</span><b>¥${esc(money(interest))}</b></div>
<div class="kv total"><span>${esc(t('wallet.bankTotal'))}</span><b>¥${esc(money(bankTotal))}</b></div>
</div>
<div class="chips wallet-actions">
<button class="btn btn-ghost btn-sm" type="button" data-action="bank-deposit">${icon('in')}${esc(t('wallet.deposit'))}</button>
<button class="btn btn-ghost btn-sm" type="button" data-action="bank-withdraw">${icon('out')}${esc(t('wallet.withdraw'))}</button>
</div>
<p class="card-sub wallet-note">${esc(t('wallet.bankNote', money(cfg.bankMinDeposit), percent(cfg.bankDailyRate)))}</p>
</div>
</section>`
      : '';
    const sessionCard = `<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('wallet.session'))}</h2><p class="card-sub">${esc(t('wallet.sessionDesc'))}</p></div></div>
<div class="card-body">
<div class="kv-list">
<div class="kv"><span>${esc(t('settings.status'))}</span><b>${esc(t(session.online ? 'settings.online' : 'settings.offline'))}</b></div>
<div class="kv"><span>${esc(t('wallet.sessionValid'))}</span><b>${esc(dateTime(session.expiresAt))}</b></div>
<div class="kv"><span>${esc(t('wallet.bindMethod'))}</span><b><code>/web bind</code></b></div>
</div>
</div>
</section>`;
    const filters = ['all', 'transfer', 'market', 'bank', 'interest']
      .map(
        (key) =>
          `<button type="button" data-filter="${key}" class="${state.ledgerFilter === key ? 'active' : ''}">${esc(t(`wallet.filter.${key}`))}</button>`,
      )
      .join('');
    view.innerHTML = `${pageHead(t('wallet.title'), t('wallet.sub'))}
<div class="stack">
${hero}
<div class="two-col">
${transfer}
<div class="stack">${bankCard}${sessionCard}</div>
</div>
<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('wallet.history'))}</h2><p class="card-sub" id="ledger-count"></p></div><div class="seg" id="ledger-filter">${filters}</div></div>
<div class="ledger-table-head"><span>${esc(t('ledger.colTime'))}</span><span>${esc(t('ledger.colKind'))}</span><span>${esc(t('ledger.colDetail'))}</span><span class="num">${esc(t('ledger.colAmount'))}</span></div>
<div class="ledger" id="ledger-list"><div class="empty">${esc(t('common.loading'))}</div></div>
<div class="card-body" id="ledger-more"></div>
</section>
</div>`;
    wireTransferForm($('#wl-form'), 'wl');
    $$('#ledger-filter button').forEach((button) =>
      button.addEventListener('click', () => {
        state.ledgerFilter = button.dataset.filter;
        $$('#ledger-filter button').forEach((node) => node.classList.toggle('active', node === button));
        renderLedgerList();
      }),
    );
    await loadLedger(true);
  }

  function renderLedgerList() {
    const list = $('#ledger-list');
    const more = $('#ledger-more');
    if (!list || !more) return;
    const rows = filteredLedger();
    const count = $('#ledger-count');
    if (count) count.textContent = t('wallet.historyCount', rows.length);
    list.innerHTML = rows.length
      ? rows.map((entry) => ledgerTableRow(entry)).join('')
      : `<div class="empty">${esc(t('wallet.empty'))}</div>`;
    more.innerHTML =
      state.ledgerHasMore && state.ledgerFilter === 'all'
        ? `<button class="btn btn-ghost btn-sm" type="button" id="ledger-load-more">${esc(t('wallet.loadMore'))}</button>`
        : '';
    const button = $('#ledger-load-more');
    if (button) button.addEventListener('click', () => loadLedger(false));
  }

  async function loadLedger(reset) {
    if (!state.session) return;
    if (reset) {
      state.ledger = [];
      state.ledgerCursor = '';
      state.ledgerHasMore = false;
    }
    try {
      const query = new URLSearchParams({ limit: '20' });
      if (!reset && state.ledgerCursor) query.set('before', state.ledgerCursor);
      const data = await api(`/api/wallet/ledger?${query.toString()}`);
      if (!state.session || state.page !== 'wallet') return;
      state.ledger.push(...(data.entries || []));
      state.ledgerCursor = data.nextCursor || '';
      state.ledgerHasMore = !!data.hasMore;
      renderLedgerList();
    } catch (err) {
      if (state.session && state.page === 'wallet') {
        const list = $('#ledger-list');
        if (list && !state.ledger.length) list.innerHTML = `<div class="empty">${esc(errorText(err))}</div>`;
        else toast(errorText(err), 'err');
      }
    }
  }

  function openBankDeposit() {
    if (!state.session || !modules().bank) return;
    const cfg = config();
    const minDeposit = Math.max(0, Number(cfg.bankMinDeposit || 0));
    const balance = Number(state.overview ? state.overview.balance : 0);
    const body = `<div class="field">
<label class="field-label" for="bank-amount">${esc(t('wallet.depositAmount'))} <span class="hint">${esc(t('wallet.availableValue', money(balance)))}</span></label>
<div class="input-wrap"><span class="input-cur">¥</span><input class="input has-cur" id="bank-amount" type="text" inputmode="numeric" autocomplete="off" placeholder="${esc(t('wallet.amountPlaceholder'))}"></div>
<p class="field-error" data-error role="alert"></p>
</div>
<div class="callout info">${icon('info')}<span>${esc(t('wallet.depositCallout', money(minDeposit), percent(cfg.bankDailyRate)))}</span></div>`;
    showModal({
      title: t('wallet.depositTitle'),
      desc: t('wallet.depositDesc', percent(cfg.bankDailyRate)),
      body,
      actions: [
        { id: 'cancel', label: t('common.cancel'), cls: 'btn-ghost' },
        {
          id: 'ok',
          label: t('wallet.depositOk'),
          cls: 'btn-primary',
          pendingLabel: t('wallet.depositPending'),
          onClick: async () => {
            const root = $('#modal-root');
            const input = $('#bank-amount', root);
            const err = $('[data-error]', root);
            const value = parseAmount(input ? input.value : '');
            if (!Number.isFinite(value) || value < 1) {
              if (input) input.classList.add('invalid');
              if (err) err.textContent = t('wallet.depositInvalid');
              return false;
            }
            if (minDeposit > 0 && value < minDeposit) {
              if (input) input.classList.add('invalid');
              if (err) err.textContent = t('wallet.minDeposit', money(minDeposit));
              return false;
            }
            if (value > balance) {
              if (input) input.classList.add('invalid');
              if (err) err.textContent = t('wallet.insufficient', money(balance));
              return false;
            }
            try {
              await api('/api/wallet/bank/deposit', { method: 'POST', body: { amount: value } });
              toast(t('wallet.bankSuccess'), 'ok');
              await refreshAfterAction();
              return true;
            } catch (error) {
              if (err) err.textContent = errorText(error);
              else toast(errorText(error), 'err');
              return false;
            }
          },
        },
      ],
    });
    const input = $('#bank-amount');
    if (input) {
      input.addEventListener('input', () => {
        input.classList.remove('invalid');
        const err = $('[data-error]', $('#modal-root'));
        if (err) err.textContent = '';
      });
      setTimeout(() => input.focus(), 30);
    }
  }

  function openBankWithdraw() {
    if (!state.session || !modules().bank) return;
    const bank = state.overview && state.overview.bank ? state.overview.bank : { principal: 0, interest: 0 };
    const principal = Number(bank.principal || 0);
    const interest = Number(bank.interest || 0);
    if (principal <= 0) {
      toast(t('wallet.withdrawNone'), 'err');
      return;
    }
    const body = `<div class="kv-list">
<div class="kv"><span>${esc(t('wallet.principal'))}</span><b>¥${esc(money(principal))}</b></div>
<div class="kv"><span>${esc(t('wallet.interest'))}</span><b>¥${esc(money(interest))}</b></div>
<div class="kv total"><span>${esc(t('wallet.bankTotal'))}</span><b>¥${esc(money(principal + interest))}</b></div>
</div>
<div class="callout info">${icon('info')}<span>${esc(t('wallet.withdrawCallout'))}</span></div>`;
    showModal({
      title: t('wallet.withdrawTitle'),
      desc: t('wallet.withdrawDesc'),
      body,
      actions: [
        { id: 'cancel', label: t('common.cancel'), cls: 'btn-ghost' },
        {
          id: 'ok',
          label: t('wallet.withdrawOk'),
          cls: 'btn-primary',
          pendingLabel: t('wallet.withdrawPending'),
          onClick: async () => {
            try {
              await api('/api/wallet/bank/withdraw', { method: 'POST', body: {} });
              toast(t('wallet.withdrawSuccess'), 'ok');
              await refreshAfterAction();
              return true;
            } catch (error) {
              toast(errorText(error), 'err');
              return false;
            }
          },
        },
      ],
    });
  }

  function itemCardHtml(item) {
    const price = Number(item.price || 0);
    const quantity = Number(item.quantity || 0);
    const unit = Number(item.unitPrice || 0);
    return `<article class="item-card">
<div class="item-top">
${tileHtml(item.name)}
<div class="item-info">
<div class="item-name">${esc(item.name)}</div>
<div class="item-by">${esc(t('market.itemBy', item.seller || '-', intFmt(quantity)))}</div>
</div>
</div>
<div class="item-foot">
<div>
<div class="price"><span class="cur">¥</span>${esc(money(price))}</div>
<div class="price-sub">${esc(t('market.unitPrice', money(unit)))}</div>
</div>
<button class="btn btn-ghost btn-sm" type="button" data-buy-listing="${esc(item.id)}">${esc(t('market.buy'))}</button>
</div>
</article>`;
  }

  function renderMarket() {
    if (!state.session) return;
    if (!modules().market) {
      navigate('overview');
      return;
    }
    const view = $('#view');
    const tab = state.marketTab;
    const tabs = ['items', 'stores', 'quote']
      .map(
        (key) =>
          `<button type="button" data-tab="${key}" class="${tab === key ? 'active' : ''}">${esc(t(`market.tab.${key}`))}</button>`,
      )
      .join('');
    let toolbarExtra = '';
    if (tab === 'items') {
      const options = ['new', 'price_asc', 'price_desc', 'name']
        .map(
          (key) =>
            `<option value="${key}" ${state.marketSort === key ? 'selected' : ''}>${esc(t(`market.sort.${key}`))}</option>`,
        )
        .join('');
      toolbarExtra = `<div class="market-search">${icon('search')}<input class="input" id="market-search" type="text" maxlength="64" placeholder="${esc(t('market.searchPlaceholder'))}" value="${esc(state.marketQuery)}" aria-label="${esc(t('market.searchLabel'))}"></div>
<div class="select-wrap"><select class="select" id="market-sort" aria-label="${esc(t('market.sortLabel'))}">${options}</select>${icon('chevron')}</div>
<span class="market-count" id="market-count"></span>`;
    } else if (tab === 'stores') {
      toolbarExtra = `<span class="market-count" id="market-count"></span>`;
    }
    let body = '';
    if (tab === 'items') {
      body = `<div class="market-grid" id="market-grid"><div class="empty market-empty">${esc(t('common.loading'))}</div></div><div class="market-more" id="market-more"></div>`;
    } else if (tab === 'stores') {
      body = `<div class="store-list" id="store-list"><div class="empty">${esc(t('common.loading'))}</div></div><div id="store-detail"></div>`;
    } else {
      body = `<div class="stack">
<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('market.quoteTitle'))}</h2><p class="card-sub">${esc(t('market.quoteSub'))}</p></div></div>
<form class="card-body stack" id="quote-form" novalidate>
<div class="field">
<label class="field-label" for="quote-item">${esc(t('market.itemName'))}</label>
<div class="input-wrap">${icon('search', 'input-lead')}<input class="input has-lead" id="quote-item" type="text" maxlength="64" autocomplete="off" placeholder="${esc(t('market.quotePlaceholder'))}"></div>
</div>
<button class="btn btn-primary" type="submit">${esc(t('market.quoteSearch'))}</button>
</form>
<div class="card-body" id="quote-result"></div>
</section>
<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('market.report'))}</h2><p class="card-sub">${esc(t('market.reportSub'))}</p></div></div>
<div class="card-body" id="report-result"><div class="empty">${esc(t('common.loading'))}</div></div>
</section>
</div>`;
    }
    view.innerHTML = `${pageHead(t('market.title'), t('market.sub'))}
<div class="stack">
<div class="market-toolbar">
<div class="seg" id="market-tabs">${tabs}</div>
${toolbarExtra}
</div>
<div id="market-body">${body}</div>
</div>`;
    $$('#market-tabs button').forEach((button) =>
      button.addEventListener('click', () => {
        state.marketTab = button.dataset.tab;
        renderMarket();
      }),
    );
    if (tab === 'items') {
      const search = $('#market-search');
      const sort = $('#market-sort');
      let timer = null;
      if (search) {
        search.addEventListener('input', () => {
          clearTimeout(timer);
          timer = setTimeout(() => {
            state.marketQuery = search.value.trim();
            loadMarket(true);
          }, 250);
        });
        search.addEventListener('keydown', (event) => {
          if (event.key !== 'Enter') return;
          event.preventDefault();
          clearTimeout(timer);
          state.marketQuery = search.value.trim();
          loadMarket(true);
        });
      }
      if (sort) {
        sort.addEventListener('change', () => {
          state.marketSort = sort.value;
          loadMarket(true);
        });
      }
      loadMarket(true);
    } else if (tab === 'stores') {
      loadStoresAll();
    } else {
      wireQuotePanel();
      loadReport();
    }
  }

  function renderMarketGrid() {
    const grid = $('#market-grid');
    const more = $('#market-more');
    if (!grid || !more) return;
    const count = $('#market-count');
    if (count) count.textContent = t('market.countItems', state.marketItems.length);
    grid.innerHTML = state.marketItems.length
      ? state.marketItems.map((item) => itemCardHtml(item)).join('')
      : `<div class="empty market-empty">${esc(t('market.empty'))}</div>`;
    more.innerHTML = state.marketHasMore
      ? `<button class="btn btn-ghost btn-sm" type="button" id="market-load-more">${esc(t('market.loadMore'))}</button>`
      : '';
    const loadMore = $('#market-load-more');
    if (loadMore) loadMore.addEventListener('click', () => loadMarket(false));
    $$('[data-buy-listing]', grid).forEach((button) =>
      button.addEventListener('click', () => {
        const item = state.marketItems.find((entry) => entry.id === button.dataset.buyListing);
        if (item) openBuyModal(item);
      }),
    );
  }

  async function loadMarket(reset) {
    if (!state.session) return;
    if (reset) {
      state.marketItems = [];
      state.marketCursor = '';
      state.marketHasMore = false;
    }
    const seq = ++state.marketSeq;
    try {
      const query = new URLSearchParams({ limit: '20', sort: state.marketSort || 'new' });
      if (state.marketQuery) query.set('q', state.marketQuery);
      if (!reset && state.marketCursor) query.set('before', state.marketCursor);
      const data = await api(`/api/market/items?${query.toString()}`);
      if (seq !== state.marketSeq || !state.session || state.page !== 'market' || state.marketTab !== 'items') return;
      state.marketItems.push(...(data.items || []));
      state.marketCursor = data.nextCursor || '';
      state.marketHasMore = !!data.hasMore;
      renderMarketGrid();
    } catch (err) {
      if (seq === state.marketSeq && state.session && state.page === 'market' && state.marketTab === 'items') {
        const grid = $('#market-grid');
        if (grid && !state.marketItems.length) grid.innerHTML = `<div class="empty market-empty">${esc(errorText(err))}</div>`;
        toast(errorText(err), 'err');
      }
    }
  }

  function openBuyModal(item) {
    const balance = state.overview ? Number(state.overview.balance) : null;
    const price = Number(item.price || 0);
    const quantity = Number(item.quantity || 0);
    const after = balance != null ? balance - price : null;
    const insufficient = after != null && after < 0;
    const body = `<div class="kv-list">
<div class="kv"><span>${esc(t('market.item'))}</span><b>${esc(item.name)} ×${esc(intFmt(quantity))}</b></div>
<div class="kv"><span>${esc(t('market.seller'))}</span><b>${avatar(item.seller || '?', 'sm')}${esc(item.seller || '-')}</b></div>
${after != null ? `<div class="kv"><span>${esc(t('market.afterBalance'))}</span><b>¥${esc(money(after))}</b></div>` : ''}
<div class="kv total"><span>${esc(t('market.total'))}</span><b>¥${esc(money(price))}</b></div>
</div>
${
  insufficient
    ? `<div class="callout">${icon('shield')}<span>${esc(t('market.insufficient', money(balance)))}</span></div>`
    : `<div class="callout info">${icon('bag')}<span>${esc(t('market.buyCallout'))}</span></div>`
}`;
    const key = idemKey();
    showModal({
      title: t('market.buyTitle'),
      desc: t('market.buyDesc'),
      body,
      actions: [
        { id: 'cancel', label: t('common.cancel'), cls: 'btn-ghost' },
        {
          id: 'ok',
          label: t('market.buyOk'),
          cls: 'btn-primary',
          pendingLabel: t('market.buyPending'),
          onClick: async () => {
            try {
              await api(`/api/market/items/${encodeURIComponent(item.id)}/buy`, {
                method: 'POST',
                headers: { 'Idempotency-Key': key },
                body: {},
              });
              toast(t('market.buySuccess'), 'ok');
              await loadOverviewQuietly();
              if (state.session && state.page === 'market' && state.marketTab === 'items') await loadMarket(true);
              return true;
            } catch (err) {
              toast(errorText(err), 'err');
              return false;
            }
          },
        },
      ],
    });
  }

  async function loadStoresAll() {
    const list = $('#store-list');
    if (!list || !state.session) return;
    try {
      const data = await api('/api/market/stores/all');
      if (!state.session || state.page !== 'market' || state.marketTab !== 'stores') return;
      state.marketStores = data.stores || [];
      const count = $('#market-count');
      if (count) count.textContent = t('market.countStores', state.marketStores.length);
      renderStoreList();
      renderStoreDetail();
    } catch (err) {
      if (state.page === 'market' && state.marketTab === 'stores') {
        list.innerHTML = `<div class="card"><div class="empty">${esc(errorText(err))}</div></div>`;
        toast(errorText(err), 'err');
      }
    }
  }

  function renderStoreList() {
    const list = $('#store-list');
    if (!list) return;
    if (!state.marketStores.length) {
      list.innerHTML = `<div class="card"><div class="empty">${esc(t('market.noStores'))}</div></div>`;
      return;
    }
    list.innerHTML = state.marketStores
      .map((store) => {
        const desc = t('market.owner', store.owner || '-') + (store.introduce ? ` · ${store.introduce}` : '');
        return `<article class="card store-card">
${avatar(store.owner || '?', 'lg')}
<div class="store-main">
<div class="store-name">${esc(store.name)}</div>
<div class="store-desc">${esc(desc)}</div>
</div>
<button class="btn btn-ghost btn-sm" type="button" data-store-id="${esc(store.id)}">${esc(t('market.viewStore'))}</button>
</article>`;
      })
      .join('');
    $$('[data-store-id]', list).forEach((button) =>
      button.addEventListener('click', () => loadStoreDetail(button.dataset.storeId)),
    );
  }

  async function loadStoreDetail(id) {
    try {
      const [detail, reviews] = await Promise.all([
        api(`/api/market/stores/${encodeURIComponent(id)}/items`),
        api(`/api/market/stores/${encodeURIComponent(id)}/reviews`),
      ]);
      if (!state.session || state.page !== 'market' || state.marketTab !== 'stores') return;
      state.marketStoreDetail = detail;
      state.marketStoreReviews = reviews.reviews || [];
      renderStoreDetail();
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }

  function renderStoreDetail() {
    const root = $('#store-detail');
    if (!root) return;
    const detail = state.marketStoreDetail;
    if (!detail) {
      root.innerHTML = '';
      return;
    }
    const store = detail.store || {};
    const items = detail.items || [];
    const reviews = state.marketStoreReviews || [];
    const itemRows = items.length
      ? items
          .map(
            (item) => `<article class="card store-card">
${tileHtml(item.name)}
<div class="store-main">
<div class="store-name">${esc(item.name)}</div>
<div class="store-desc">${esc(item.introduce || '')}</div>
</div>
<div class="store-stats"><div class="store-stat"><span>${esc(t('market.price'))}</span><b>¥${esc(money(item.price))}</b></div></div>
<input class="input input-sm store-count" type="number" min="1" max="9999" value="1" aria-label="${esc(t('market.buyCount'))}">
<button class="btn btn-primary btn-sm" type="button" data-buy-store="${esc(item.id)}">${esc(t('market.buy'))}</button>
</article>`,
          )
          .join('')
      : `<div class="card"><div class="empty">${esc(t('market.noStoreItems'))}</div></div>`;
    const reviewRows = reviews.length
      ? reviews
          .map(
            (review) => `<article class="card store-card">
${avatar(review.buyerName || '?', 'lg')}
<div class="store-main">
<div class="store-name">${esc(review.buyerName || '-')}<span class="tag tag-amber">${esc(t('market.ratingStars', review.rating))}</span></div>
<div class="store-desc">${esc(review.content || '')}${review.time ? ` · ${esc(dateTime(review.time))}` : ''}</div>
</div>
</article>`,
          )
          .join('')
      : `<div class="card"><div class="empty">${esc(t('market.noReviews'))}</div></div>`;
    root.innerHTML = `<section class="card">
<div class="card-head">
<div><h2 class="card-title">${esc(store.name || store.id || '')}</h2><p class="card-sub">${esc(t('market.owner', store.owner || '-'))}${store.introduce ? ` · ${esc(store.introduce)}` : ''}</p></div>
<button class="btn btn-ghost btn-sm" type="button" id="store-back">${esc(t('market.backStores'))}</button>
</div>
<div class="card-body stack">
<div class="card-sub">${esc(t('market.storeItems'))}</div>
<div class="store-list">${itemRows}</div>
<div class="card-sub">${esc(t('market.reviews'))} · ${esc(t('market.reviewCount', reviews.length))}</div>
<div class="store-list">${reviewRows}</div>
</div>
</section>`;
    const back = $('#store-back');
    if (back) {
      back.addEventListener('click', () => {
        state.marketStoreDetail = null;
        state.marketStoreReviews = [];
        renderStoreDetail();
      });
    }
    $$('[data-buy-store]', root).forEach((button) =>
      button.addEventListener('click', () => {
        const item = items.find((entry) => entry.id === button.dataset.buyStore);
        if (!item) return;
        const card = button.closest('.store-card');
        const input = card ? card.querySelector('input') : null;
        const count = Number(input ? input.value : 1);
        if (!Number.isInteger(count) || count < 1 || count > 9999) {
          toast(t('error.invalid_argument'), 'err');
          return;
        }
        openStoreBuyModal(item, store, count);
      }),
    );
  }

  function openStoreBuyModal(item, store, count) {
    const price = Number(item.price || 0);
    const total = price * count;
    const body = `<div class="kv-list">
<div class="kv"><span>${esc(t('market.store'))}</span><b>${esc(store.name || store.id || '')}</b></div>
<div class="kv"><span>${esc(t('market.item'))}</span><b>${esc(item.name)} ×${esc(intFmt(count))}</b></div>
<div class="kv"><span>${esc(t('market.unitPriceLabel'))}</span><b>¥${esc(money(price))}</b></div>
<div class="kv total"><span>${esc(t('market.total'))}</span><b>¥${esc(money(total))}</b></div>
</div>
<div class="callout info">${icon('bag')}<span>${esc(t('market.storeBuyCallout'))}</span></div>`;
    const key = idemKey();
    showModal({
      title: t('market.storeBuyTitle'),
      desc: t('market.storeBuyDesc'),
      body,
      actions: [
        { id: 'cancel', label: t('common.cancel'), cls: 'btn-ghost' },
        {
          id: 'ok',
          label: t('market.storeBuyOk'),
          cls: 'btn-primary',
          pendingLabel: t('market.storeBuyPending'),
          onClick: async () => {
            try {
              await api(`/api/market/stores/items/${encodeURIComponent(item.id)}/buy`, {
                method: 'POST',
                headers: { 'Idempotency-Key': key },
                body: { count },
              });
              toast(t('market.storeBuySuccess'), 'ok');
              await loadOverviewQuietly();
              if (state.session && state.page === 'market' && state.marketTab === 'stores' && store.id) {
                await loadStoreDetail(store.id);
              }
              return true;
            } catch (err) {
              toast(errorText(err), 'err');
              return false;
            }
          },
        },
      ],
    });
  }

  function wireQuotePanel() {
    const form = $('#quote-form');
    if (form) {
      form.addEventListener('submit', async (event) => {
        event.preventDefault();
        const input = $('#quote-item');
        const item = input ? input.value.trim() : '';
        if (!item) return;
        try {
          const data = await api(`/api/market/quote?item=${encodeURIComponent(item)}`);
          if (!state.session || state.page !== 'market' || state.marketTab !== 'quote') return;
          state.marketQuote = data;
          renderQuote();
        } catch (err) {
          toast(errorText(err), 'err');
        }
      });
    }
    renderQuote();
  }

  function renderQuote() {
    const root = $('#quote-result');
    if (!root) return;
    const quote = state.marketQuote;
    if (!quote) {
      root.innerHTML = `<div class="empty">${esc(t('market.quoteHint'))}</div>`;
      return;
    }
    if (!quote.found) {
      root.innerHTML = `<div class="empty">${esc(t('market.noQuote'))}</div>`;
      return;
    }
    root.innerHTML = `<div class="kv-list">
<div class="kv"><span>${esc(t('market.quoteItem', quote.item || ''))}</span><b>¥${esc(money(quote.lastPrice))}</b></div>
<div class="kv"><span>${esc(t('market.quoteAvg7d'))}</span><b>¥${esc(money(quote.avg7d))}</b></div>
<div class="kv"><span>${esc(t('market.quoteAvg30d'))}</span><b>¥${esc(money(quote.avg30d))}</b></div>
<div class="kv"><span>${esc(t('market.quoteRange30d'))}</span><b>¥${esc(money(quote.min30d))} - ¥${esc(money(quote.max30d))}</b></div>
<div class="kv"><span>${esc(t('market.trades30d'))}</span><b>${esc(quote.count30d)}</b></div>
</div>`;
  }

  async function loadReport() {
    if (!state.session) return;
    try {
      const data = await api('/api/market/report?days=7');
      if (!state.session || state.page !== 'market' || state.marketTab !== 'quote') return;
      state.marketReport = data;
      renderReport();
    } catch (err) {
      const root = $('#report-result');
      if (root && state.page === 'market' && state.marketTab === 'quote') {
        root.innerHTML = `<div class="empty">${esc(errorText(err))}</div>`;
      }
    }
  }

  function renderReport() {
    const root = $('#report-result');
    if (!root) return;
    const report = state.marketReport;
    if (!report) {
      root.innerHTML = `<div class="empty">${esc(t('common.loading'))}</div>`;
      return;
    }
    const top = (rows) =>
      (rows || []).length
        ? `<div class="kv-list">${rows
            .map((row) => `<div class="kv"><span>${esc(row.name)}</span><b>¥${esc(money(row.value))}</b></div>`)
            .join('')}</div>`
        : `<div class="empty">${esc(t('common.empty'))}</div>`;
    root.innerHTML = `<div class="stack">
<div class="kv-list">
<div class="kv"><span>${esc(t('market.reportCount'))}</span><b>${esc(report.count)}</b></div>
<div class="kv"><span>${esc(t('market.reportTurnover'))}</span><b>¥${esc(money(report.turnover))}</b></div>
<div class="kv"><span>${esc(t('market.reportTax'))}</span><b>¥${esc(money(report.tax))}</b></div>
<div class="kv"><span>${esc(t('market.reportSellers'))}</span><b>${esc(report.activeSellers)}</b></div>
</div>
<div class="card-sub">${esc(t('market.topVolume'))}</div>
${top(report.topVolume)}
<div class="card-sub">${esc(t('market.topTurnover'))}</div>
${top(report.topTurnover)}
</div>`;
  }

  function chatMessageHtml(message) {
    const me = state.session && message.uuid === state.session.player.uuid;
    return `<div class="msg ${me ? 'me' : ''}">
${avatar(message.name || '?')}
<div class="msg-body">
<div class="msg-meta">
<span class="msg-name">${esc(message.name || '?')}</span>
${me ? `<span class="tag tag-brand">${esc(t('chat.me'))}</span>` : ''}
<span class="msg-time">${esc(timeShort(message.time))}</span>
</div>
<div class="msg-text">${esc(message.content || '')}</div>
</div>
</div>`;
  }

  function renderChat() {
    if (!state.session) return;
    const view = $('#view');
    const canSend = !!modules().chat;
    const maxLength = Math.max(1, Number(config().chatMaxLength || 256));
    view.innerHTML = `${pageHead(t('chat.title'), t('chat.sub'), t('chat.onlineAside', state.online), 'chat-aside')}
<section class="card chat-card">
<div class="chat-main">
<div class="chat-head"><div class="chat-title">${icon('chat')}${esc(t('chat.title'))}<span class="tag tag-green">${esc(t('chat.realtime'))}</span></div><div class="chat-head-note"><i class="dot"></i>${esc(t('chat.hint'))}</div></div>
<div class="chat-stream" id="chat-stream"><div class="empty">${esc(t('common.loading'))}</div></div>
${
  canSend
    ? `<div class="chat-composer"><form class="composer-box" id="chat-form">
<textarea id="chat-input" rows="1" maxlength="${esc(maxLength)}" placeholder="${esc(t('chat.placeholder'))}" aria-label="${esc(t('chat.placeholder'))}"></textarea>
<div class="composer-bar">
<span class="composer-hint"><kbd>Enter</kbd> ${esc(t('chat.hintSend'))} <kbd>Shift</kbd> + <kbd>Enter</kbd> ${esc(t('chat.hintNewline'))}</span>
<span class="composer-right"><span class="composer-count" id="chat-count">0 / ${esc(maxLength)}</span><button class="send-btn" type="submit" id="chat-send" aria-label="${esc(t('chat.send'))}" disabled>${icon('send')}</button></span>
</div>
</form></div>`
    : `<div class="card-body"><div class="hint">${esc(t('error.module_disabled'))}</div></div>`
}
</div>
<aside class="chat-side">
<div class="side-title"><span>${esc(t('chat.online'))}</span><b id="chat-online-count">${esc(state.online)}</b></div>
<div id="chat-online"></div>
<p class="chat-side-note">${esc(t('chat.sideNote'))}</p>
</aside>
</section>`;
    wireChatComposer(maxLength, canSend);
    renderChatOnline();
    renderChatStream();
    loadChat(true);
  }

  function wireChatComposer(maxLength, canSend) {
    if (!canSend) return;
    const form = $('#chat-form');
    const input = $('#chat-input');
    const button = $('#chat-send');
    const count = $('#chat-count');
    if (!form || !input || !button) return;
    const autoGrow = () => {
      input.style.height = 'auto';
      input.style.height = `${Math.min(input.scrollHeight, 110)}px`;
    };
    const update = () => {
      const length = Array.from(input.value).length;
      if (count) count.textContent = t('chat.count', length, maxLength);
      button.disabled = input.value.trim().length === 0 || length > maxLength;
      autoGrow();
    };
    input.addEventListener('input', update);
    input.addEventListener('keydown', (event) => {
      if (event.key === 'Enter' && !event.shiftKey && !event.isComposing) {
        event.preventDefault();
        if (!button.disabled) form.requestSubmit();
      }
    });
    form.addEventListener('submit', async (event) => {
      event.preventDefault();
      const content = input.value.trim();
      if (!content) return;
      button.disabled = true;
      try {
        const data = await api('/api/chat/messages', { method: 'POST', body: { content } });
        input.value = '';
        update();
        if (data && data.message) appendChat(data.message);
      } catch (err) {
        toast(errorText(err), 'err');
        update();
      }
    });
    update();
  }

  function renderChatStream() {
    const stream = $('#chat-stream');
    if (!stream) return;
    const more = state.chatHasMore
      ? `<div class="chat-more"><button class="btn btn-ghost btn-sm" type="button" id="chat-load-more">${esc(t('chat.loadMore'))}</button></div>`
      : '';
    stream.innerHTML =
      more +
      (state.chat.length
        ? state.chat.map((message) => chatMessageHtml(message)).join('')
        : `<div class="empty">${esc(t('chat.empty'))}</div>`);
    const loadMore = $('#chat-load-more');
    if (loadMore) loadMore.addEventListener('click', () => loadChat(false));
    stream.scrollTop = stream.scrollHeight;
  }

  function renderChatOnline() {
    const list = $('#chat-online');
    const count = $('#chat-online-count');
    if (count) count.textContent = String(state.online);
    const aside = $('#chat-aside');
    if (aside) aside.textContent = t('chat.onlineAside', state.online);
    if (!list) return;
    if (!state.onlineNames.length) {
      list.innerHTML = `<div class="empty">${esc(t('chat.onlineEmpty'))}</div>`;
      return;
    }
    list.innerHTML = state.onlineNames
      .map(
        (name) =>
          `<div class="member">${avatar(name, 'sm')}<span class="member-name">${esc(name)}</span><i class="member-state"></i></div>`,
      )
      .join('');
  }

  async function loadChat(reset) {
    if (!state.session) return;
    try {
      const query = new URLSearchParams({ limit: '50' });
      if (!reset && state.chatBefore) query.set('before', state.chatBefore);
      const data = await api(`/api/chat/history?${query.toString()}`);
      if (!state.session || state.page !== 'chat') return;
      const messages = data.messages || [];
      if (reset) state.chat = messages;
      else state.chat = messages.concat(state.chat);
      state.chatBefore = messages.length ? messages[0].id : state.chatBefore;
      state.chatHasMore = !!data.hasMore;
      renderChatStream();
      renderChatOnline();
    } catch (err) {
      if (state.session && state.page === 'chat') {
        const stream = $('#chat-stream');
        if (stream && !state.chat.length) stream.innerHTML = `<div class="empty">${esc(errorText(err))}</div>`;
        else toast(errorText(err), 'err');
      }
    }
  }

  function appendChat(message) {
    if (!message || state.chat.some((item) => item.id === message.id)) return;
    state.chat.push(message);
    if (state.chat.length > 200) state.chat.shift();
    if (state.page === 'chat') renderChatStream();
  }

  function renderRanking() {
    if (!state.session) return;
    const view = $('#view');
    const tab = state.rankTab;
    view.innerHTML = `${pageHead(t('ranking.title'), t('ranking.sub'), t('ranking.aside'))}
<div class="stack">
<div class="seg" id="rank-tabs">
<button type="button" data-tab="wealth" class="${tab === 'wealth' ? 'active' : ''}">${esc(t('ranking.wealth'))}</button>
<button type="button" data-tab="stores" class="${tab === 'stores' ? 'active' : ''}">${esc(t('ranking.stores'))}</button>
</div>
<section class="card">
<div class="rank-list" id="rank-body"><div class="empty">${esc(t('common.loading'))}</div></div>
<div class="rank-foot" id="rank-foot"></div>
</section>
</div>`;
    $$('#rank-tabs button').forEach((button) =>
      button.addEventListener('click', () => {
        state.rankTab = button.dataset.tab;
        renderRanking();
      }),
    );
    if (tab === 'wealth') loadWealthRanking();
    else loadStoreRanking();
  }

  function applyRankWidths(root = document) {
    $$('[data-pct]', root).forEach((node) => {
      const value = Math.max(0, Math.min(100, Number(node.dataset.pct) || 0));
      node.style.setProperty('width', `${value}%`);
    });
  }

  async function loadWealthRanking() {
    const body = $('#rank-body');
    if (!body || !state.session) return;
    try {
      const data = await api('/api/ranking/wealth');
      if (!state.session || state.page !== 'ranking' || state.rankTab !== 'wealth') return;
      const entries = data.entries || [];
      state.wealthRanking = entries;
      if (!entries.length) {
        body.innerHTML = `<div class="empty">${esc(t('ranking.empty'))}</div>`;
        const foot = $('#rank-foot');
        if (foot) foot.innerHTML = `${icon('clock')}${esc(t('ranking.footWealth'))}`;
        return;
      }
      const max = Math.max(1, ...entries.map((entry) => Number(entry.balance || 0)));
      const me = state.session.player.name;
      body.innerHTML = entries
        .map((entry, index) => {
          const isMe = entry.name === me;
          const pct = Math.max(8, Math.round((Number(entry.balance || 0) / max) * 100));
          return `<div class="rank-row ${isMe ? 'me' : ''} ${index < 3 ? 'top' : ''}">
<span class="rank-no">${esc(entry.rank)}</span>
<div class="rank-who">${avatar(entry.name)}<span class="rank-name">${esc(entry.name)}${isMe ? `<span class="tag tag-brand">${esc(t('ranking.me'))}</span>` : ''}</span></div>
<div class="rank-bar"><span class="rank-fill" data-pct="${pct}"></span></div>
<span class="rank-value">¥${esc(money(entry.balance))}</span>
</div>`;
        })
        .join('');
      const foot = $('#rank-foot');
      if (foot) foot.innerHTML = `${icon('clock')}${esc(t('ranking.footWealth'))}`;
      applyRankWidths(body);
    } catch (err) {
      if (state.session && state.page === 'ranking') body.innerHTML = `<div class="empty">${esc(errorText(err))}</div>`;
    }
  }

  async function loadStoreRanking() {
    const body = $('#rank-body');
    if (!body || !state.session) return;
    try {
      const data = await api('/api/ranking/stores');
      if (!state.session || state.page !== 'ranking' || state.rankTab !== 'stores') return;
      const stores = data.stores || [];
      state.storeRanking = stores;
      if (!stores.length) {
        body.innerHTML = `<div class="empty">${esc(t('ranking.empty'))}</div>`;
        const foot = $('#rank-foot');
        if (foot) foot.innerHTML = `${icon('clock')}${esc(t('ranking.footStores'))}`;
        return;
      }
      const total = stores.length;
      body.innerHTML = stores
        .map((store, index) => {
          const pct = Math.max(8, Math.round(((total - index) / total) * 100));
          return `<div class="rank-row ${index < 3 ? 'top' : ''}">
<span class="rank-no">${esc(store.rank || index + 1)}</span>
<div class="rank-who">${avatar(store.owner || '?')}<span class="rank-name">${esc(store.name)}</span></div>
<div class="rank-bar"><span class="rank-fill" data-pct="${pct}"></span></div>
<span class="rank-value">${esc(store.owner || '-')}</span>
</div>`;
        })
        .join('');
      const foot = $('#rank-foot');
      if (foot) foot.innerHTML = `${icon('clock')}${esc(t('ranking.footStores'))}`;
      applyRankWidths(body);
    } catch (err) {
      if (state.session && state.page === 'ranking') body.innerHTML = `<div class="empty">${esc(errorText(err))}</div>`;
    }
  }

  async function renderNotices() {
    if (!state.session) return;
    const view = $('#view');
    view.innerHTML = `${pageHead(t('notice.title'), t('notice.sub'))}<div class="stack" id="notice-list"><div class="card"><div class="empty">${esc(t('common.loading'))}</div></div></div>`;
    try {
      const data = await api('/api/notices');
      if (!state.session || state.page !== 'notices') return;
      state.notices = data.notices || [];
      const list = $('#notice-list');
      if (!list) return;
      list.innerHTML = state.notices.length
        ? state.notices
            .map(
              (item) => `<article class="card">
<div class="card-head"><div><h2 class="card-title">${esc(item.title || item.id || '')}</h2><p class="card-sub">${esc(t('notice.priority', item.priority || 0))}</p></div>${item.popup ? `<span class="tag tag-green">${esc(t('notice.popup'))}</span>` : ''}</div>
<div class="card-body notice-content">${(item.content || []).map((line) => `<p>${esc(line)}</p>`).join('') || `<div class="empty">${esc(t('notice.emptyContent'))}</div>`}</div>
</article>`,
            )
            .join('')
        : `<div class="card"><div class="empty">${esc(t('notice.empty'))}</div></div>`;
    } catch (err) {
      if (!state.session || state.page !== 'notices') return;
      const list = $('#notice-list');
      if (list) list.innerHTML = `<div class="card"><div class="empty">${esc(errorText(err))}</div></div>`;
    }
  }

  async function renderAdmin() {
    if (!state.session) return;
    if (!state.session.admin) {
      navigate('overview');
      return;
    }
    const view = $('#view');
    view.innerHTML = `${pageHead(t('admin.title'), t('admin.sub'))}
<div class="stack">
<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('admin.sessions'))}</h2><p class="card-sub">${esc(t('admin.sessionsSub'))}</p></div></div>
<div class="ledger" id="admin-sessions"><div class="empty">${esc(t('common.loading'))}</div></div>
</section>
<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('admin.audit'))}</h2><p class="card-sub">${esc(t('admin.auditSub'))}</p></div></div>
<div class="ledger" id="admin-audit"><div class="empty">${esc(t('common.loading'))}</div></div>
<div class="card-body"><button class="btn btn-ghost btn-block" type="button" id="admin-audit-more" hidden>${esc(t('common.more'))}</button></div>
</section>
</div>`;
    const more = $('#admin-audit-more');
    if (more) more.addEventListener('click', () => loadAdminAudit(false));
    await Promise.all([loadAdminSessions(), loadAdminAudit(true)]);
  }

  async function loadAdminSessions() {
    const target = $('#admin-sessions');
    if (!target || !state.session) return;
    try {
      const data = await api('/api/admin/sessions');
      if (!state.session || state.page !== 'admin') return;
      state.adminSessions = data.sessions || [];
      renderAdminSessions();
    } catch (err) {
      target.innerHTML = `<div class="empty">${esc(errorText(err))}</div>`;
    }
  }

  function renderAdminSessions() {
    const target = $('#admin-sessions');
    if (!target) return;
    if (!state.adminSessions.length) {
      target.innerHTML = `<div class="empty">${esc(t('admin.noSessions'))}</div>`;
      return;
    }
    target.innerHTML = state.adminSessions
      .map(
        (session) => `<div class="ledger-row">
<span class="ticon ${session.online ? 'green' : 'gray'}">${icon('shield')}</span>
<div class="ledger-main">
<div class="ledger-title">${esc(session.name)}${session.admin ? ` <span class="tag tag-amber">${esc(t('admin.adminTag'))}</span>` : ''}</div>
<div class="ledger-meta">${esc(session.uuid)} · ${esc(t('admin.sessionMeta', dateTime(session.createdAt), dateTime(session.expireAt), dateTime(session.lastSeenAt)))}</div>
</div>
<button class="btn btn-ghost btn-sm" type="button" data-revoke-player="${esc(session.uuid)}" data-player="${esc(session.name)}">${esc(t('admin.revokeAll'))}</button>
<button class="btn btn-sm" type="button" data-revoke-session="${esc(session.id)}" data-player="${esc(session.name)}">${esc(t('admin.revoke'))}</button>
</div>`,
      )
      .join('');
    $$('[data-revoke-session]', target).forEach((button) =>
      button.addEventListener('click', () => {
        confirmDialog({
          title: t('admin.revokeTitle'),
          desc: t('admin.revokeDesc', button.dataset.player),
          confirmLabel: t('admin.revoke'),
          onConfirm: () => revokeSession(button.dataset.revokeSession),
        });
      }),
    );
    $$('[data-revoke-player]', target).forEach((button) =>
      button.addEventListener('click', () => {
        confirmDialog({
          title: t('admin.revokePlayerTitle'),
          desc: t('admin.revokePlayerDesc', button.dataset.player),
          confirmLabel: t('admin.revokeAll'),
          onConfirm: () => revokePlayer(button.dataset.revokePlayer),
        });
      }),
    );
  }

  async function revokeSession(id) {
    try {
      await api(`/api/admin/sessions/${encodeURIComponent(id)}/revoke`, { method: 'POST', body: {} });
      toast(t('admin.revoked'), 'ok');
      await Promise.all([loadAdminSessions(), loadAdminAudit(true)]);
      return true;
    } catch (err) {
      toast(errorText(err), 'err');
      return false;
    }
  }

  async function revokePlayer(uuid) {
    try {
      await api(`/api/admin/players/${encodeURIComponent(uuid)}/revoke`, { method: 'POST', body: {} });
      toast(t('admin.revoked'), 'ok');
      await Promise.all([loadAdminSessions(), loadAdminAudit(true)]);
      return true;
    } catch (err) {
      toast(errorText(err), 'err');
      return false;
    }
  }

  async function loadAdminAudit(reset) {
    const target = $('#admin-audit');
    if (!target || !state.session) return;
    try {
      const query = new URLSearchParams({ limit: '50' });
      if (!reset && state.adminAuditCursor) query.set('before', state.adminAuditCursor);
      const data = await api(`/api/admin/audit?${query.toString()}`);
      if (!state.session || state.page !== 'admin') return;
      const entries = data.entries || [];
      if (reset) state.adminAudit = [];
      state.adminAudit.push(...entries);
      state.adminAuditCursor = entries.length ? entries[entries.length - 1].id : state.adminAuditCursor;
      state.adminAuditHasMore = entries.length >= 50;
      renderAdminAudit();
    } catch (err) {
      target.innerHTML = `<div class="empty">${esc(errorText(err))}</div>`;
    }
  }

  function renderAdminAudit() {
    const target = $('#admin-audit');
    if (!target) return;
    const more = $('#admin-audit-more');
    if (more) more.hidden = !state.adminAuditHasMore;
    if (!state.adminAudit.length) {
      target.innerHTML = `<div class="empty">${esc(t('admin.noAudit'))}</div>`;
      return;
    }
    target.innerHTML = state.adminAudit
      .map(
        (entry) => `<div class="ledger-row">
<span class="ticon cyan">${icon('clock')}</span>
<div class="ledger-main">
<div class="ledger-title">${esc(entry.action)} · ${esc(entry.actorName || entry.actorUuid || '-')}</div>
<div class="ledger-meta">${esc(dateTime(entry.time))} · ${esc(t('admin.auditTarget', entry.target || '-'))}${entry.detail ? ` · ${esc(entry.detail)}` : ''}</div>
</div>
</div>`,
      )
      .join('');
  }

  function renderSettings() {
    if (!state.session) return;
    const view = $('#view');
    const session = state.session;
    const mods = modules();
    const name = session.player.name;
    const langOptions = Object.entries(state.locales)
      .map(
        ([code, name]) =>
          `<option value="${esc(code)}" ${state.lang === code ? 'selected' : ''}>${esc(name)}</option>`,
      )
      .join('');
    const moduleRows = ['wallet', 'transfer', 'bank', 'market', 'chat', 'notice']
      .map(
        (key) => `<div class="setting-row">
<div class="setting-main"><div class="setting-label">${esc(t(`settings.module.${key}`))}</div><div class="setting-desc">${esc(t(`settings.moduleDesc.${key}`))}</div></div>
<span class="tag ${mods[key] ? 'tag-green' : 'tag-gray'}">${esc(t(mods[key] ? 'settings.enabled' : 'settings.disabled'))}</span>
</div>`,
      )
      .join('');
    view.innerHTML = `${pageHead(t('settings.title'), t('settings.sub'))}
<div class="stack">
<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('settings.account'))}</h2><p class="card-sub">${esc(t('settings.accountSub'))}</p></div></div>
<div class="setting-row">
<div class="setting-main"><div class="setting-label">${esc(t('settings.player'))}</div><div class="setting-desc">${esc(t('settings.playerDesc'))}</div></div>
<span class="setting-value">${avatar(name, 'sm')} ${esc(name)}</span>
</div>
<div class="setting-row">
<div class="setting-main"><div class="setting-label">${esc(t('settings.uuid'))}</div><div class="setting-desc">${esc(t('settings.uuidDesc'))}</div></div>
<span class="setting-value mono">${esc(session.player.uuid)}</span>
</div>
<div class="setting-row">
<div class="setting-main"><div class="setting-label">${esc(t('settings.status'))}</div><div class="setting-desc">${esc(t('settings.expires', dateTime(session.expiresAt)))}</div></div>
<span class="tag ${session.online ? 'tag-green' : 'tag-gray'}">${esc(t(session.online ? 'settings.online' : 'settings.offline'))}</span>
</div>
<div class="setting-row">
<div class="setting-main"><div class="setting-label">${esc(t('settings.logout'))}</div><div class="setting-desc">${esc(t('settings.logoutDesc'))}</div></div>
<button class="btn btn-danger btn-sm" type="button" data-action="logout">${esc(t('settings.logout'))}</button>
</div>
</section>
<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('settings.preferences'))}</h2><p class="card-sub">${esc(t('settings.preferencesSub'))}</p></div></div>
<div class="setting-row">
<div class="setting-main"><div class="setting-label">${esc(t('settings.language'))}</div><div class="setting-desc">${esc(t('settings.languageDesc'))}</div></div>
<div class="select-wrap"><select class="select" id="lang-select" aria-label="${esc(t('settings.language'))}">${langOptions}</select>${icon('chevron')}</div>
</div>
<div class="setting-row">
<div class="setting-main"><div class="setting-label">${esc(t('settings.notify'))}</div><div class="setting-desc">${esc(t('settings.notifyDesc'))}</div></div>
<button class="toggle ${state.notify ? 'on' : ''}" type="button" role="switch" aria-pressed="${state.notify}" aria-label="${esc(t('settings.notify'))}" data-action="toggle-notify"></button>
</div>
<div class="setting-row">
<div class="setting-main"><div class="setting-label">${esc(t('settings.syncTip'))}</div><div class="setting-desc">${esc(t('settings.syncTipDesc'))}</div></div>
<button class="toggle ${state.syncTip ? 'on' : ''}" type="button" role="switch" aria-pressed="${state.syncTip}" aria-label="${esc(t('settings.syncTip'))}" data-action="toggle-sync"></button>
</div>
</section>
<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('settings.modules'))}</h2><p class="card-sub">${esc(t('settings.modulesSub'))}</p></div></div>
${moduleRows}
</section>
<section class="card">
<div class="card-head"><div><h2 class="card-title">${esc(t('settings.about'))}</h2><p class="card-sub">${esc(t('settings.aboutSub'))}</p></div></div>
<div class="setting-row">
<div class="setting-main"><div class="setting-label">${esc(t('settings.product'))}</div><div class="setting-desc">${esc(t('settings.productDesc'))}</div></div>
<span class="setting-value">LOICollectionA</span>
</div>
<div class="setting-row">
<div class="setting-main"><div class="setting-label">${esc(t('settings.endpoint'))}</div><div class="setting-desc">${esc(t('settings.endpointDesc'))}</div></div>
<span class="setting-value mono">${esc(location.origin)}</span>
</div>
<div class="setting-row">
<div class="setting-main"><div class="setting-label">${esc(t('settings.protocol'))}</div><div class="setting-desc">${esc(t('settings.protocolDesc'))}</div></div>
<span class="setting-value">${esc(t('settings.protocolValue'))}</span>
</div>
</section>
</div>`;
    const select = $('#lang-select');
    if (select) {
      select.addEventListener('change', async (event) => {
        const lang = event.target.value;
        try {
          localStorage.setItem('loi_lang', lang);
        } catch (err) {
          /* ignore */
        }
        await loadDict(lang);
        applyStaticI18n();
        renderSettings();
      });
    }
  }

  async function doLogout() {
    try {
      await api('/api/auth/logout', { method: 'POST', body: {} });
    } catch (err) {
      /* ignore */
    }
    closeWs();
    state.session = null;
    resetSessionState();
    history.replaceState(null, '', location.pathname);
    showBind();
    return true;
  }

  function expireSession() {
    closeWs();
    state.session = null;
    resetSessionState();
    toast(t('toast.sessionExpired'), 'err');
    showBind();
  }

  function connectWs() {
    closeWs();
    if (!state.session) return;
    const protocol = location.protocol === 'https:' ? 'wss' : 'ws';
    let socket;
    try {
      socket = new WebSocket(`${protocol}://${location.host}/api/ws`);
    } catch (err) {
      return;
    }
    state.ws = socket;
    state.wsClosedByUser = false;
    socket.addEventListener('open', () => {
      state.wsRetry = 0;
      if (state.wsPing) clearInterval(state.wsPing);
      state.wsPing = setInterval(() => {
        if (socket.readyState === WebSocket.OPEN) socket.send(JSON.stringify({ type: 'ping' }));
      }, 25000);
    });
    socket.addEventListener('message', (event) => {
      let payload;
      try {
        payload = JSON.parse(event.data);
      } catch (err) {
        return;
      }
      handleWsEvent(payload.event, payload.data || {});
    });
    socket.addEventListener('close', () => {
      if (state.wsPing) {
        clearInterval(state.wsPing);
        state.wsPing = null;
      }
      if (state.ws === socket) state.ws = null;
      if (state.ws && state.ws !== socket) return;
      if (!state.session || state.wsClosedByUser) return;
      api('/api/session', { noAuthRedirect: true }).catch((err) => {
        if (err && err.code === 'unauthorized') expireSession();
      });
      const delay = Math.min(10000, 1000 * 2 ** state.wsRetry++);
      setTimeout(() => {
        if (state.session) connectWs();
      }, delay);
    });
  }

  function closeWs() {
    state.wsClosedByUser = true;
    if (state.wsPing) {
      clearInterval(state.wsPing);
      state.wsPing = null;
    }
    if (state.ws) {
      try {
        state.ws.close();
      } catch (err) {
        /* ignore */
      }
      state.ws = null;
    }
  }

  function handleWsEvent(event, data) {
    if (!event) return;
    if (event === 'chat.message') {
      if (state.page === 'chat') {
        appendChat(data);
      } else if (state.notify && state.session && data.uuid !== state.session.player.uuid && data.name) {
        toast(t('toast.chatMessage', data.name), 'ok');
      }
    } else if (event === 'presence') {
      state.online = Number(data.online || 0);
      state.onlineNames = Array.isArray(data.players)
        ? data.players.map((player) => (typeof player === 'string' ? player : player && player.name ? player.name : '')).filter(Boolean)
        : [];
      updateTopbar();
      if (state.page === 'overview') updateOnlineCard();
      else if (state.page === 'chat') renderChatOnline();
    } else if (event === 'wallet.transfer') {
      if (!state.session) return;
      const me = state.session.player.uuid;
      if (data.toUuid === me) toast(t('toast.transferIn', data.fromName || '-', money(data.amount)), 'ok');
      else if (data.fromUuid === me) toast(t('toast.transferOut', data.toName || '-', money(data.amount)), 'ok');
      else return;
      loadOverviewQuietly().then(() => {
        if (!state.session) return;
        if (state.page === 'overview') renderOverview();
        else if (state.page === 'wallet') renderWallet();
      });
    } else if (event === 'market.sold') {
      if (!state.session) return;
      const me = state.session.player.uuid;
      if (data.buyerUuid === me || data.sellerUuid === me) {
        toast(t('toast.marketSold', data.itemName || '-', money(data.price)), 'ok');
        if (state.page === 'market' && state.marketTab === 'items') loadMarket(true);
        loadOverviewQuietly();
      }
    } else if (event === 'delivery.queued') {
      if (!state.session) return;
      if (state.syncTip) toast(t('toast.deliveryQueued', data.itemName || '-'), 'ok');
    } else if (event === 'session.expired') {
      expireSession();
    }
  }

  function wireCodeBoxes() {
    const boxes = $$('.code-box');
    boxes.forEach((box, index) => {
      box.addEventListener('input', () => {
        box.value = box.value
          .replace(/[^a-zA-Z0-9]/g, '')
          .toUpperCase()
          .slice(0, 1);
        box.classList.toggle('filled', Boolean(box.value));
        const error = $('#bind-error');
        if (error) error.textContent = '';
        if (box.value && index + 1 < boxes.length) boxes[index + 1].focus();
      });
      box.addEventListener('keydown', (event) => {
        if (event.key === 'Backspace' && !box.value && index > 0) boxes[index - 1].focus();
        if (event.key === 'ArrowLeft' && index > 0) boxes[index - 1].focus();
        if (event.key === 'ArrowRight' && index + 1 < boxes.length) boxes[index + 1].focus();
        if (event.key === 'Enter') submitBind();
      });
      box.addEventListener('paste', (event) => {
        event.preventDefault();
        const text = (event.clipboardData || window.clipboardData)
          .getData('text')
          .replace(/[^a-zA-Z0-9]/g, '')
          .toUpperCase()
          .slice(0, boxes.length);
        Array.from(text).forEach((ch, offset) => {
          if (!boxes[index + offset]) return;
          boxes[index + offset].value = ch;
          boxes[index + offset].classList.add('filled');
        });
        const next = boxes[Math.min(boxes.length - 1, index + text.length)];
        if (next) next.focus();
      });
      box.addEventListener('focus', () => box.select());
    });
  }

  let bindBusy = false;

  async function submitBind() {
    if (bindBusy) return;
    const error = $('#bind-error');
    if (error) error.textContent = '';
    const boxes = $$('.code-box');
    const code = boxes
      .map((box) => box.value)
      .join('')
      .trim();
    if (code.length !== boxes.length) {
      if (error) error.textContent = t('bind.error.invalid');
      return;
    }
    bindBusy = true;
    const button = $('#bind-submit');
    if (button) {
      button.disabled = true;
      button.textContent = t('bind.pending');
    }
    try {
      await api('/api/auth/bind', { method: 'POST', body: { code }, noAuthRedirect: true });
      const session = await api('/api/session', { noAuthRedirect: true });
      state.session = session;
      bindBusy = false;
      if (button) {
        button.disabled = false;
        button.textContent = t('bind.submit');
      }
      enterApp();
    } catch (err) {
      bindBusy = false;
      if (button) {
        button.disabled = false;
        button.textContent = t('bind.submit');
      }
      if (error) error.textContent = errorText(err);
    }
  }

  function persistPreference(key, value) {
    try {
      localStorage.setItem(key, value ? '1' : '0');
    } catch (err) {
      /* ignore */
    }
  }

  function bindGlobalEvents() {
    document.addEventListener('click', (event) => {
      const target = event.target instanceof Element ? event.target : null;
      if (!target) return;
      const action = target.closest('[data-action]');
      if (!action) return;
      const name = action.dataset.action;
      if (name === 'quick-transfer') {
        if (!state.session || !modules().transfer) return;
        if (state.page !== 'wallet') navigate('wallet');
        setTimeout(() => {
          const input = $('#wl-target');
          if (input) input.focus();
        }, 30);
      } else if (name === 'logout') {
        confirmDialog({
          title: t('settings.logout'),
          desc: t('settings.logoutDesc'),
          confirmLabel: t('settings.logoutOk'),
          danger: true,
          onConfirm: doLogout,
        });
      } else if (name === 'bank-deposit') {
        openBankDeposit();
      } else if (name === 'bank-withdraw') {
        openBankWithdraw();
      } else if (name === 'toggle-notify' || name === 'toggle-sync') {
        const key = name === 'toggle-notify' ? 'notify' : 'syncTip';
        state[key] = !state[key];
        persistPreference(key === 'notify' ? 'loi_notify' : 'loi_sync_tip', state[key]);
        action.classList.toggle('on', state[key]);
        action.setAttribute('aria-pressed', String(state[key]));
        toast(t(state[key] ? 'settings.tipOn' : 'settings.tipOff'), 'ok');
      }
    });
    $$('#nav .nav-item').forEach((link) =>
      link.addEventListener('click', (event) => {
        event.preventDefault();
        navigate(link.dataset.page);
      }),
    );
    window.addEventListener('hashchange', () => {
      if (!state.session) return;
      const page = location.hash.replace(/^#\//, '') || 'overview';
      if (page !== state.page) navigate(page);
    });
  }

  async function boot() {
    try {
      state.notify = localStorage.getItem('loi_notify') !== '0';
      state.syncTip = localStorage.getItem('loi_sync_tip') !== '0';
      state.lang =
        localStorage.getItem('loi_lang') ||
        (navigator.language && navigator.language.startsWith('zh') ? 'zh_CN' : 'en_US');
    } catch (err) {
      state.lang = navigator.language && navigator.language.startsWith('zh') ? 'zh_CN' : 'en_US';
    }
    await loadDict(state.lang);
    applyStaticI18n();
    wireCodeBoxes();
    bindGlobalEvents();
    try {
      const session = await api('/api/session', { noAuthRedirect: true });
      state.session = session;
      enterApp();
    } catch (err) {
      showBind(err.code === 'network' ? 'bind.error.network' : '');
    }
  }

  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', boot);
  else boot();
})();
