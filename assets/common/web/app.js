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
    marketStores: [],
    marketMyItems: [],
    marketInventory: [],
    marketStoreList: [],
    marketStoreDetail: null,
    marketStoreReviews: [],
    marketWanted: [],
    marketAuctions: [],
    marketQuote: null,
    marketReport: null,
    chat: [],
    chatBefore: '',
    chatHasMore: false,
    notices: [],
    wealthRanking: [],
    storeRanking: [],
    adminSessions: [],
    adminAudit: [],
    adminAuditCursor: '',
    adminAuditHasMore: false,
    ws: null,
    wsPing: null,
    wsRetry: 0,
    wsClosedByUser: false,
  };
  const locale = () => (state.lang === 'zh_CN' ? 'zh-CN' : 'en-US');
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
  const money = (value) => new Intl.NumberFormat(locale(), { maximumFractionDigits: 2 }).format(Number(value || 0));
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
    const dot = document.createElement('i');
    dot.className = 'dot';
    const text = document.createElement('span');
    text.textContent = message;
    node.appendChild(dot);
    node.appendChild(text);
    root.appendChild(node);
    setTimeout(() => node.remove(), 4200);
  }
  function openModal({ title, desc, confirmText, cancelText, onConfirm }) {
    const root = $('#modal-root');
    root.textContent = '';
    const overlay = document.createElement('div');
    overlay.className = 'overlay';
    const modal = document.createElement('div');
    modal.className = 'modal';
    modal.setAttribute('role', 'dialog');
    modal.setAttribute('aria-modal', 'true');
    const heading = document.createElement('h2');
    heading.className = 'modal-title';
    heading.textContent = title || '';
    modal.appendChild(heading);
    if (desc) {
      const p = document.createElement('p');
      p.className = 'modal-desc';
      p.textContent = desc;
      modal.appendChild(p);
    }
    const actions = document.createElement('div');
    actions.className = 'modal-actions';
    const cancel = document.createElement('button');
    cancel.type = 'button';
    cancel.className = 'btn btn-ghost';
    cancel.textContent = cancelText || t('common.cancel');
    const confirm = document.createElement('button');
    confirm.type = 'button';
    confirm.className = 'btn btn-primary';
    confirm.textContent = confirmText || t('common.confirm');
    actions.appendChild(cancel);
    actions.appendChild(confirm);
    modal.appendChild(actions);
    overlay.appendChild(modal);
    root.appendChild(overlay);
    const close = () => {
      root.textContent = '';
      document.removeEventListener('keydown', onKey);
    };
    const onKey = (event) => {
      if (event.key === 'Escape') close();
    };
    document.addEventListener('keydown', onKey);
    cancel.addEventListener('click', close);
    confirm.addEventListener('click', () => {
      close();
      if (onConfirm) onConfirm();
    });
    overlay.addEventListener('click', (event) => {
      if (event.target === overlay) close();
    });
    confirm.focus();
  }
  function applyStaticI18n() {
    document.documentElement.lang = state.lang === 'zh_CN' ? 'zh-CN' : 'en';
    $$('[data-i18n]').forEach((node) => {
      node.textContent = t(node.dataset.i18n);
    });
    const bindTitle = $('#bind-title');
    if (bindTitle) bindTitle.textContent = t('bind.title');
    const bindDesc = $('#bind-desc');
    if (bindDesc) bindDesc.textContent = t('bind.desc');
    const bindSubmit = $('#bind-submit');
    if (bindSubmit) bindSubmit.textContent = t('bind.submit');
    const brandSub = $('#brand-sub');
    if (brandSub) brandSub.textContent = t('brand.sub');
    const quick = $('#quick-transfer-label');
    if (quick) quick.textContent = t('nav.quickTransfer');
    $$('.code-box').forEach((box, index) => box.setAttribute('aria-label', t('bind.codeLabel', index + 1)));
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
    state.lang = lang;
    try {
      const response = await fetch(`/lang/${lang}.json`, { credentials: 'same-origin' });
      state.dict = await response.json();
    } catch (err) {
      state.dict = {};
    }
  }
  function showBind(errorKey = '') {
    $('#shell').hidden = true;
    $('#bind').hidden = false;
    const error = $('#bind-error');
    if (error) error.textContent = errorKey ? t(errorKey) : '';
    const first = $('.code-box');
    if (first) first.focus();
  }
  function enterApp() {
    $('#bind').hidden = true;
    $('#shell').hidden = false;
    state.page = 'overview';
    applyStaticI18n();
    updateNav();
    connectWs();
    navigate('overview');
  }
  function updateNav() {
    const modules = state.session ? state.session.modules : {};
    const allowed = {
      overview: true,
      wallet: !!modules.wallet,
      market: !!modules.market,
      chat: !!modules.chat,
      notices: !!modules.notice,
      ranking: true,
      admin: !!(state.session && state.session.admin),
      settings: true,
    };
    $$('#nav .nav-item').forEach((node) => {
      node.hidden = !allowed[node.dataset.page];
    });
    const quick = $('[data-action="quick-transfer"]');
    if (quick) quick.hidden = !modules.transfer;
  }
  function navigate(page) {
    const modules = state.session ? state.session.modules : {};
    const allowed = {
      overview: true,
      wallet: !!modules.wallet,
      market: !!modules.market,
      chat: !!modules.chat,
      notices: !!modules.notice,
      ranking: true,
      admin: !!(state.session && state.session.admin),
      settings: true,
    };
    if (!allowed[page]) page = 'overview';
    state.page = page;
    $$('#nav .nav-item').forEach((node) => node.classList.toggle('active', node.dataset.page === page));
    if (location.hash !== `#/${page}`) history.replaceState(null, '', `#/${page}`);
    updateTopbar();
    const view = $('#view');
    view.textContent = '';
    view.innerHTML = `<div class="empty">${esc(t('common.loading'))}</div>`;
    if (page === 'overview') renderOverview();
    else if (page === 'wallet') renderWallet();
    else if (page === 'market') renderMarket();
    else if (page === 'chat') renderChat();
    else if (page === 'notices') renderNotices();
    else if (page === 'ranking') renderRanking();
    else if (page === 'admin') renderAdmin();
    else renderSettings();
  }
  function pageHead(title, sub) {
    return `<div class="page-head"><div><h1 class="page-title">${esc(title)}</h1><p class="page-sub">${esc(sub)}</p></div></div>`;
  }
  function ledgerTitle(entry) {
    if (entry.type === 'transfer') {
      return entry.direction === 'out'
        ? t('ledger.transferOut', entry.toName || entry.toUuid)
        : t('ledger.transferIn', entry.fromName || entry.fromUuid);
    }
    if (entry.type === 'bank_deposit') return t('ledger.bankDeposit');
    if (entry.type === 'bank_withdraw') return t('ledger.bankWithdraw');
    if (entry.type === 'bank_interest') return t('ledger.bankInterest');
    if (entry.type && entry.type.startsWith('redenvelope')) return t('ledger.redEnvelope');
    if (entry.type === 'market' || entry.type === 'market_buy' || entry.type === 'market_sell')
      return t('ledger.market');
    return t('ledger.unknown');
  }
  function ledgerKind(entry) {
    if (entry.type === 'transfer') return 'transfer';
    if (entry.type === 'bank_deposit' || entry.type === 'bank_withdraw') return 'bank';
    if (entry.type === 'bank_interest') return 'interest';
    return 'market';
  }
  function ledgerSigned(entry) {
    const outgoing = entry.direction === 'out';
    if (entry.type === 'transfer') return outgoing ? -(entry.amount + (entry.fee || 0)) : entry.amount;
    if (entry.type === 'bank_deposit' || entry.type === 'bank_withdraw') return outgoing ? -entry.amount : entry.amount;
    if (entry.type === 'bank_interest') return entry.amount - (entry.fee || 0);
    return outgoing ? -entry.amount : entry.amount;
  }
  function ledgerRow(entry, compact = false) {
    const kind = ledgerKind(entry);
    const signed = ledgerSigned(entry);
    const tone = kind === 'transfer' ? (signed >= 0 ? 'in' : 'out') : kind;
    const tint = { in: 'blue', out: 'gray', market: 'amber', interest: 'green', bank: 'cyan' }[tone] || 'gray';
    const iconName = { in: 'in', out: 'out', market: 'bag', interest: 'trend', bank: 'bank' }[tone] || 'clock';
    const meta = [dateTime(entry.time)];
    if (entry.fee > 0) meta.push(t('ledger.fee', money(entry.fee)));
    return `<div class="ledger-row">
<span class="ticon ${tint}">${icon(iconName)}</span>
<div class="ledger-main">
<div class="ledger-title">${esc(ledgerTitle(entry))}</div>
<div class="ledger-meta">${esc(meta.join(' · '))}</div>
</div>
<span class="amount ${signed >= 0 ? 'plus' : 'minus'}">${signed >= 0 ? '+' : '−'}${esc(money(Math.abs(signed)))}</span>
</div>`;
  }
  function transferForm(prefix) {
    return `<form id="${prefix}-form" class="card-body" novalidate>
<div class="field">
<label class="field-label" for="${prefix}-target">${esc(t('overview.target'))}</label>
<input class="input" id="${prefix}-target" name="target" type="text" maxlength="32" autocomplete="off" spellcheck="false" placeholder="${esc(t('overview.targetPlaceholder'))}">
</div>
<div class="field">
<label class="field-label" for="${prefix}-amount">${esc(t('overview.amount'))}</label>
<input class="input" id="${prefix}-amount" name="amount" type="text" inputmode="numeric" autocomplete="off" placeholder="${esc(t('overview.amountPlaceholder'))}">
</div>
<div class="field">
<label class="field-label" for="${prefix}-note">${esc(t('wallet.note'))}</label>
<input class="input" id="${prefix}-note" name="note" type="text" maxlength="64" autocomplete="off" placeholder="${esc(t('wallet.notePlaceholder'))}">
</div>
<p class="field-error" id="${prefix}-error" role="alert"></p>
<button class="btn btn-primary btn-block" type="submit">${esc(t('wallet.submit'))}</button>
</form>`;
  }
  function wireTransferForm(prefix) {
    const form = $(`#${prefix}-form`);
    if (!form) return;
    form.addEventListener('submit', (event) => {
      event.preventDefault();
      if (!form.dataset.idem) form.dataset.idem = idemKey();
      submitTransfer(prefix, false, form.dataset.idem);
    });
  }
  async function submitTransfer(prefix, confirmed, key) {
    const form = $(`#${prefix}-form`);
    const errEl = $(`#${prefix}-error`);
    if (!form || !errEl) return;
    errEl.textContent = '';
    const target = $(`#${prefix}-target`).value.trim();
    const amount = Number($(`#${prefix}-amount`).value.trim());
    const noteInput = $(`#${prefix}-note`);
    const note = noteInput ? noteInput.value.trim() : '';
    if (!target || !Number.isInteger(amount) || amount < 1 || amount > 999999999) {
      errEl.textContent = t('error.invalid_argument');
      delete form.dataset.idem;
      return;
    }
    const threshold = Number(state.session.config.transferConfirmThreshold || 0);
    if (!confirmed && threshold > 0 && amount > threshold) {
      openModal({
        title: t('wallet.confirmTitle'),
        desc: t('wallet.confirmDesc', target),
        confirmText: t('wallet.confirmOk'),
        onConfirm: () => submitTransfer(prefix, true, key),
      });
      return;
    }
    try {
      await api('/api/wallet/transfer', {
        method: 'POST',
        headers: { 'Idempotency-Key': key },
        body: { target, amount, note, confirmed: !!confirmed },
      });
      delete form.dataset.idem;
      form.reset();
      toast(t('wallet.success'), 'ok');
      if (state.page === 'overview') renderOverview();
      else if (state.page === 'wallet') renderWallet();
    } catch (err) {
      if (err.code === 'confirm_required') {
        openModal({
          title: t('wallet.confirmTitle'),
          desc: t('wallet.confirmDesc', target),
          confirmText: t('wallet.confirmOk'),
          onConfirm: () => submitTransfer(prefix, true, key),
        });
        return;
      }
      if (err.code !== 'idempotency_conflict' && err.code !== 'request_timeout') delete form.dataset.idem;
      errEl.textContent = errorText(err);
    }
  }
  async function renderOverview() {
    const view = $('#view');
    try {
      const data = await api('/api/overview');
      state.overview = data;
      state.online = data.online || 0;
      updateTopbar();
      const recent = (data.recentLedger || []).length
        ? data.recentLedger.map((entry) => ledgerRow(entry, true)).join('')
        : `<div class="empty">${esc(t('overview.noRecent'))}</div>`;
      const quick = state.session.modules.transfer
        ? `<section class="card">
<div class="card-head"><div><div class="card-title">${esc(t('overview.quick'))}</div><div class="card-sub">${esc(t('overview.quickDesc'))}</div></div></div>
${transferForm('ov')}
</section>`
        : '';
      const server = data.server || {};
      const nodeId = Number(server.nodeId || 0);
      const serverCard = `<section class="card server-card">
<div class="card-head">
<div><div class="card-title">${esc(t('overview.server'))}</div><div class="card-sub">${esc(t('overview.serverSub', nodeId))}</div></div>
<span class="tag ${server.syncEnabled ? 'tag-green' : 'tag-gray'}">${esc(t(server.syncEnabled ? 'overview.syncOn' : 'overview.syncOff'))}</span>
</div>
<div class="card-body server-grid">
<div class="server-metric">
<span class="server-label">${esc(t('overview.cpu'))}</span>
<b>${esc((Number(server.cpuPercent) || 0).toFixed(1))}%</b>
</div>
<div class="server-metric">
<span class="server-label">${esc(t('overview.memory'))}</span>
<b>${esc((Number(server.memoryPercent) || 0).toFixed(1))}%</b>
<span class="server-sub">${esc(formatMb(server.memoryUsedMb))} / ${esc(formatMb(server.memoryTotalMb))}</span>
</div>
<div class="server-metric">
<span class="server-label">${esc(t('overview.uptime'))}</span>
<b>${esc(formatUptime(server.uptimeSeconds))}</b>
</div>
<div class="server-metric">
<span class="server-label">${esc(t('overview.node'))}</span>
<b>#${esc(nodeId || '-')}</b>
</div>
</div>
</section>`;
      view.innerHTML = `${pageHead(t('overview.title'), t('overview.sub'))}
<section class="stat-grid">
<article class="card stat">
<div class="stat-label">${icon('wallet')}${esc(t('overview.balance'))}</div>
<div class="stat-value"><span class="cur">¥</span>${esc(money(data.balance))}</div>
<div class="stat-foot">${esc(t('overview.totalPlayers'))}: ${esc(data.online)}</div>
</article>
<article class="card stat">
<div class="stat-label">${icon('bank')}${esc(t('overview.bank'))}</div>
<div class="stat-value"><span class="cur">¥</span>${esc(money(data.bank ? data.bank.principal + data.bank.interest : 0))}</div>
<div class="stat-foot">${esc(t('overview.principal', money(data.bank ? data.bank.principal : 0)))} · ${esc(t('overview.interest', money(data.bank ? data.bank.interest : 0)))}</div>
</article>
<article class="card stat">
<div class="stat-label">${icon('rank')}${esc(t('overview.rank'))}</div>
<div class="stat-value">#${esc(data.rank > 0 ? data.rank : '-')}<span class="unit">/ ${esc(data.rankTotal || 0)}</span></div>
<div class="stat-foot">${esc(t('overview.rankOf', data.rank > 0 ? data.rank : '-', data.rankTotal || 0))}</div>
</article>
</section>
${serverCard}
<div class="two-col">
<section class="card">
<div class="card-head"><div><div class="card-title">${esc(t('overview.recent'))}</div></div><a class="card-link" href="#/wallet">${esc(t('nav.wallet'))}</a></div>
<div class="ledger">${recent}</div>
</section>
${quick}
</div>`;
      wireTransferForm('ov');
    } catch (err) {
      view.innerHTML = `<div class="empty">${esc(errorText(err))}</div>`;
    }
  }
  function filteredLedger() {
    if (state.ledgerFilter === 'all') return state.ledger;
    return state.ledger.filter((entry) => ledgerKind(entry) === state.ledgerFilter);
  }
  function renderWallet() {
    const view = $('#view');
    const bank = state.session.modules.bank
      ? `<section class="card">
<div class="card-head"><div><div class="card-title">${esc(t('wallet.bank'))}</div><div class="card-sub">${esc(t('wallet.bankDesc'))}</div></div></div>
<div class="card-body">
<div class="kv-list">
<div class="kv"><span>${esc(t('wallet.principal'))}</span><b class="mono">${esc(money(state.overview && state.overview.bank ? state.overview.bank.principal : 0))}</b></div>
<div class="kv"><span>${esc(t('wallet.interest'))}</span><b class="mono">${esc(money(state.overview && state.overview.bank ? state.overview.bank.interest : 0))}</b></div>
</div>
<div class="field">
<label class="field-label" for="bank-amount">${esc(t('wallet.deposit'))}</label>
<input class="input" id="bank-amount" type="text" inputmode="numeric" placeholder="${esc(t('wallet.depositPlaceholder'))}">
</div>
<p class="field-error" id="bank-error" role="alert"></p>
<div class="actions">
<button class="btn btn-primary" type="button" id="bank-deposit">${esc(t('wallet.deposit'))}</button>
<button class="btn btn-ghost" type="button" id="bank-withdraw">${esc(t('wallet.withdraw'))}</button>
</div>
</div>
</section>`
      : '';
    const transfer = state.session.modules.transfer
      ? `<section class="card">
<div class="card-head"><div><div class="card-title">${esc(t('wallet.transfer'))}</div><div class="card-sub">${esc(t('wallet.transferDesc'))}</div></div></div>
${transferForm('wl')}
<div class="card-body"><div class="hint">${esc(t('wallet.feeHint', state.session.config.exchangeRate, state.session.config.transferConfirmThreshold))}</div></div>
</section>`
      : '';
    const filters = ['all', 'transfer', 'market', 'bank', 'interest']
      .map(
        (key) =>
          `<button type="button" data-filter="${key}" class="${state.ledgerFilter === key ? 'active' : ''}">${esc(t(`wallet.filter.${key}`))}</button>`,
      )
      .join('');
    view.innerHTML = `${pageHead(t('wallet.title'), t('wallet.sub'))}
<div class="two-col">
<section class="card">
<div class="card-head"><div><div class="card-title">${esc(t('wallet.history'))}</div></div><div class="seg" id="ledger-filter">${filters}</div></div>
<div class="ledger" id="ledger-list"></div>
<div class="card-body" id="ledger-more"></div>
</section>
<div class="stack">${transfer}${bank}</div>
</div>`;
    wireTransferForm('wl');
    renderLedgerList();
    $$('#ledger-filter button').forEach((btn) =>
      btn.addEventListener('click', () => {
        state.ledgerFilter = btn.dataset.filter;
        $$('#ledger-filter button').forEach((node) => node.classList.toggle('active', node === btn));
        renderLedgerList();
      }),
    );
    const deposit = $('#bank-deposit');
    const withdraw = $('#bank-withdraw');
    if (deposit) deposit.addEventListener('click', () => bankAction('deposit'));
    if (withdraw) withdraw.addEventListener('click', () => bankAction('withdraw'));
    loadLedger(true);
  }
  function renderLedgerList() {
    const list = $('#ledger-list');
    const more = $('#ledger-more');
    if (!list || !more) return;
    const rows = filteredLedger();
    list.innerHTML = rows.length
      ? rows.map((entry) => ledgerRow(entry)).join('')
      : `<div class="empty">${esc(t('wallet.empty'))}</div>`;
    more.innerHTML =
      state.ledgerHasMore && state.ledgerFilter === 'all'
        ? `<button class="btn btn-ghost btn-sm" type="button" id="ledger-load-more">${esc(t('wallet.loadMore'))}</button>`
        : '';
    const button = $('#ledger-load-more');
    if (button) button.addEventListener('click', () => loadLedger(false));
  }
  async function loadLedger(reset) {
    try {
      const query = new URLSearchParams({ limit: '20' });
      if (!reset && state.ledgerCursor) query.set('before', state.ledgerCursor);
      const data = await api(`/api/wallet/ledger?${query.toString()}`);
      if (reset) state.ledger = [];
      state.ledger.push(...(data.entries || []));
      state.ledgerCursor = data.nextCursor || '';
      state.ledgerHasMore = !!data.hasMore;
      if (state.page === 'wallet') renderLedgerList();
    } catch (err) {
      if (state.page === 'wallet') toast(errorText(err), 'err');
    }
  }
  async function bankAction(action) {
    const errEl = $('#bank-error');
    if (errEl) errEl.textContent = '';
    const body = {};
    if (action === 'deposit') {
      const amount = Number(($('#bank-amount') || {}).value || '');
      if (!Number.isInteger(amount) || amount < 1 || amount > 999999999) {
        if (errEl) errEl.textContent = t('error.invalid_argument');
        return;
      }
      body.amount = amount;
    }
    try {
      await api(`/api/wallet/bank/${action}`, { method: 'POST', body });
      toast(t(action === 'deposit' ? 'wallet.bankSuccess' : 'wallet.withdrawSuccess'), 'ok');
      await loadOverviewQuietly();
      renderWallet();
    } catch (err) {
      if (errEl) errEl.textContent = errorText(err);
    }
  }
  async function loadOverviewQuietly() {
    try {
      const data = await api('/api/overview');
      state.overview = data;
      state.online = data.online || 0;
      updateTopbar();
    } catch (err) {
      // ignore
    }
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
  const MARKET_TABS = ['items', 'my', 'stores', 'wanted', 'auctions', 'quote'];

  function renderMarket() {
    const view = $('#view');
    view.innerHTML = `${pageHead(t('market.title'), t('market.sub'))}
<section class="card">
<div class="card-head">
<div class="seg" id="market-tabs">
${MARKET_TABS.map(
  (tab) =>
    `<button type="button" data-tab="${tab}" class="${state.marketTab === tab ? 'active' : ''}">${esc(t(`market.tab.${tab}`))}</button>`,
).join('')}
</div>
<span class="market-count" id="market-count"></span>
</div>
<div class="card-body" id="market-body"></div>
</section>`;
    $$('#market-tabs button').forEach((btn) =>
      btn.addEventListener('click', () => {
        state.marketTab = btn.dataset.tab;
        $$('#market-tabs button').forEach((node) => node.classList.toggle('active', node === btn));
        renderMarketBody();
        loadMarketTab();
      }),
    );
    renderMarketBody();
    loadMarketTab();
  }

  function loadMarketTab() {
    if (state.marketTab === 'items') loadMarket(true);
    else if (state.marketTab === 'my') {
      loadMyMarketItems();
      loadInventory();
    } else if (state.marketTab === 'stores') {
      loadAllStores();
      loadInventory();
    } else if (state.marketTab === 'wanted') {
      loadWanted();
      loadInventory();
    } else if (state.marketTab === 'auctions') {
      loadAuctions();
      loadInventory();
    } else if (state.marketTab === 'quote') loadReport();
  }
  function inventoryOptions() {
    return state.marketInventory.length
      ? state.marketInventory
          .map(
            (item) =>
              `<option value="${esc(item.slot)}" data-type="${esc(item.type)}" data-name="${esc(item.name)}">${esc(item.name)} × ${esc(item.count)} (${esc(item.type)})</option>`,
          )
          .join('')
      : `<option value="">${esc(t('market.inventoryEmpty'))}</option>`;
  }

  function renderMarketBody() {
    const body = $('#market-body');
    if (!body) return;
    if (state.marketTab === 'items') {
      body.innerHTML = `<div class="market-toolbar">
<form class="market-search" id="market-search-form">
<input class="input" id="market-search" type="text" maxlength="64" placeholder="${esc(t('market.searchPlaceholder'))}" value="${esc(state.marketQuery)}">
</form>
<div class="select-wrap"><select class="select" id="market-sort">${['new', 'price_asc', 'price_desc', 'name'].map((key) => `<option value="${key}" ${state.marketSort === key ? 'selected' : ''}>${esc(t(`market.sort.${key}`))}</option>`).join('')}</select></div>
</div>
<div class="market-grid" id="market-grid"></div>
<div id="market-more" class="card-body"></div>`;
      const search = $('#market-search-form');
      search.addEventListener('submit', (event) => {
        event.preventDefault();
        state.marketQuery = $('#market-search').value.trim();
        loadMarket(true);
      });
      $('#market-sort').addEventListener('change', (event) => {
        state.marketSort = event.target.value;
        loadMarket(true);
      });
      renderMarketItems();
    } else if (state.marketTab === 'my') {
      body.innerHTML = `<section class="stack">
<div class="card-sub">${esc(t('market.sellDesc'))}</div>
<form class="market-form" id="market-sell-form">
<div class="field"><label class="field-label">${esc(t('market.inventory'))}</label><div class="select-wrap"><select class="select" id="sell-slot">${inventoryOptions()}</select></div></div>
<div class="field"><label class="field-label">${esc(t('market.itemName'))}</label><input class="input" id="sell-name" maxlength="64"></div>
<div class="field"><label class="field-label">${esc(t('market.priceLabel'))}</label><input class="input" id="sell-price" inputmode="numeric" placeholder="1 - 999999999"></div>
<div class="field"><label class="field-label">${esc(t('market.introduce'))}</label><input class="input" id="sell-introduce" maxlength="256"></div>
<button class="btn btn-primary" type="submit">${esc(t('market.sell'))}</button>
</form>
<div class="card-head"><div class="card-title">${esc(t('market.myItems'))}</div></div>
<div class="market-grid" id="my-market-grid"></div>
</section>`;
      $('#market-sell-form').addEventListener('submit', submitSellItem);
      $('#sell-slot').addEventListener('change', (event) => {
        const opt = event.target.selectedOptions[0];
        const nameInput = $('#sell-name');
        if (nameInput && !nameInput.value && opt) nameInput.value = opt.dataset.name || '';
      });
      renderMyMarketItems();
    } else if (state.marketTab === 'stores') {
      body.innerHTML = `<section class="stack">
<div class="market-toolbar">
<button class="btn btn-ghost btn-sm" type="button" id="store-refresh">${esc(t('common.retry'))}</button>
<button class="btn btn-ghost btn-sm" type="button" id="store-create-toggle">${esc(t('market.storeCreate'))}</button>
<button class="btn btn-ghost btn-sm" type="button" id="store-dissolve">${esc(t('market.storeDissolve'))}</button>
</div>
<form class="market-form" id="store-create-form" hidden>
<div class="field"><label class="field-label">${esc(t('market.storeName'))}</label><input class="input" id="store-name" maxlength="64"></div>
<div class="field"><label class="field-label">${esc(t('market.icon'))}</label><input class="input" id="store-icon" maxlength="64" placeholder="minecraft:chest"></div>
<div class="field"><label class="field-label">${esc(t('market.introduce'))}</label><input class="input" id="store-introduce" maxlength="256"></div>
<button class="btn btn-primary" type="submit">${esc(t('market.storeCreate'))}</button>
</form>
<div class="store-list" id="store-list"></div>
<div id="store-detail"></div>
</section>`;
      $('#store-refresh').addEventListener('click', loadAllStores);
      $('#store-create-toggle').addEventListener('click', () => {
        const form = $('#store-create-form');
        if (form) form.hidden = !form.hidden;
      });
      $('#store-dissolve').addEventListener('click', dissolveStore);
      $('#store-create-form').addEventListener('submit', submitCreateStore);
      renderAllStores();
      renderStoreDetail();
    } else if (state.marketTab === 'wanted') {
      body.innerHTML = `<section class="stack">
<form class="market-form" id="wanted-create-form">
<div class="field"><label class="field-label">${esc(t('market.inventory'))}</label><div class="select-wrap"><select class="select" id="wanted-slot">${inventoryOptions()}</select></div></div>
<div class="field"><label class="field-label">${esc(t('market.itemName'))}</label><input class="input" id="wanted-name" maxlength="64"></div>
<div class="field"><label class="field-label">${esc(t('market.unitPriceLabel'))}</label><input class="input" id="wanted-price" inputmode="numeric"></div>
<div class="field"><label class="field-label">${esc(t('market.amount'))}</label><input class="input" id="wanted-amount" inputmode="numeric" value="1"></div>
<button class="btn btn-primary" type="submit">${esc(t('market.wantedCreate'))}</button>
</form>
<div class="market-grid" id="wanted-list"></div>
</section>`;
      $('#wanted-create-form').addEventListener('submit', submitCreateWanted);
      renderWanted();
    } else if (state.marketTab === 'auctions') {
      body.innerHTML = `<section class="stack">
<form class="market-form" id="auction-create-form">
<div class="field"><label class="field-label">${esc(t('market.inventory'))}</label><div class="select-wrap"><select class="select" id="auction-slot">${inventoryOptions()}</select></div></div>
<div class="field"><label class="field-label">${esc(t('market.itemName'))}</label><input class="input" id="auction-name" maxlength="64"></div>
<div class="field"><label class="field-label">${esc(t('market.startPrice'))}</label><input class="input" id="auction-price" inputmode="numeric"></div>
<div class="field"><label class="field-label">${esc(t('market.duration'))}</label><input class="input" id="auction-duration" inputmode="numeric" value="3600"></div>
<button class="btn btn-primary" type="submit">${esc(t('market.auctionCreate'))}</button>
</form>
<div class="market-grid" id="auction-list"></div>
</section>`;
      $('#auction-create-form').addEventListener('submit', submitCreateAuction);
      renderAuctions();
    } else {
      body.innerHTML = `<section class="stack">
<form class="market-search" id="quote-form">
<input class="input" id="quote-item" maxlength="64" placeholder="${esc(t('market.quotePlaceholder'))}">
<button class="btn btn-ghost btn-sm" type="submit">${esc(t('market.quoteSearch'))}</button>
</form>
<div id="quote-result"></div>
<div class="card-head"><div class="card-title">${esc(t('market.report'))}</div></div>
<div id="report-result"></div>
</section>`;
      $('#quote-form').addEventListener('submit', submitQuote);
      renderQuote();
      renderReport();
    }
  }
  function renderMarketItems() {
    const grid = $('#market-grid');
    const more = $('#market-more');
    if (!grid || !more) return;
    const count = $('#market-count');
    if (count) count.textContent = String(state.marketItems.length);
    if (!state.marketItems.length) {
      grid.innerHTML = `<div class="empty">${esc(t('market.empty'))}</div>`;
    } else {
      grid.innerHTML = state.marketItems
        .map(
          (item) => `<article class="item-card">
<div class="item-top">
<div class="item-tile">${glyph(glyphFor(item.name))}</div>
<div class="item-info">
<div class="item-name">${esc(item.name)}</div>
<div class="item-by">${esc(t('market.seller', item.seller))}</div>
</div>
</div>
<div class="item-foot">
<div><div class="price">${esc(money(item.price))}</div><div class="price-sub">${esc(t('market.unitPrice', money(item.unitPrice)))} · ${esc(t('market.quantity', item.quantity))}</div></div>
<button class="btn btn-ghost btn-sm" type="button" data-action="buy" data-id="${esc(item.id)}" data-name="${esc(item.name)}" data-qty="${esc(item.quantity)}" data-price="${esc(item.price)}">${esc(t('market.buy'))}</button>
</div>
</article>`,
        )
        .join('');
    }
    more.innerHTML = state.marketHasMore
      ? `<button class="btn btn-ghost btn-sm" type="button" id="market-load-more">${esc(t('market.loadMore'))}</button>`
      : '';
    const button = $('#market-load-more');
    if (button) button.addEventListener('click', () => loadMarket(false));
    $$('[data-action="buy"]', grid).forEach((btn) =>
      btn.addEventListener('click', () => {
        const item = {
          id: btn.dataset.id,
          name: btn.dataset.name,
          quantity: Number(btn.dataset.qty),
          price: Number(btn.dataset.price),
        };
        openModal({
          title: t('market.buyTitle'),
          desc: t('market.buyDesc', item.name, item.quantity, money(item.price)),
          confirmText: t('market.buyOk'),
          onConfirm: () => buyListing(item),
        });
      }),
    );
  }
  async function loadMarket(reset) {
    try {
      const query = new URLSearchParams({ limit: '20', sort: state.marketSort });
      if (state.marketQuery) query.set('q', state.marketQuery);
      if (!reset && state.marketCursor) query.set('before', state.marketCursor);
      const data = await api(`/api/market/items?${query.toString()}`);
      if (reset) state.marketItems = [];
      state.marketItems.push(...(data.items || []));
      state.marketCursor = data.nextCursor || '';
      state.marketHasMore = !!data.hasMore;
      if (state.page === 'market' && state.marketTab === 'items') renderMarketItems();
    } catch (err) {
      if (state.page === 'market') toast(errorText(err), 'err');
    }
  }
  async function buyListing(item) {
    try {
      await api(`/api/market/items/${encodeURIComponent(item.id)}/buy`, {
        method: 'POST',
        headers: { 'Idempotency-Key': idemKey() },
        body: {},
      });
      toast(t('market.buySuccess'), 'ok');
      loadMarket(true);
      loadOverviewQuietly();
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function loadStores() {
    try {
      const data = await api('/api/market/stores');
      state.marketStores = data.stores || [];
      if (state.page === 'market' && state.marketTab === 'stores') renderStores();
    } catch (err) {
      if (state.page === 'market') toast(errorText(err), 'err');
    }
  }
  function renderStores() {
    const list = $('#store-list');
    if (!list) return;
    const count = $('#market-count');
    if (count) count.textContent = String(state.marketStores.length);
    list.innerHTML = state.marketStores.length
      ? state.marketStores
          .map(
            (store) => `<div class="store-card">
<div class="item-tile">${icon('bag')}</div>
<div class="store-main">
<div class="store-name">${esc(store.name)}</div>
<div class="store-desc">${esc(store.introduce)}</div>
</div>
<div class="store-stats"><span class="store-stat">${esc(t('market.owner', store.owner))}</span></div>
</div>`,
          )
          .join('')
      : `<div class="empty">${esc(t('market.noStores'))}</div>`;
  }
  async function loadMyMarketItems() {
    try {
      const data = await api('/api/market/my/items');
      state.marketMyItems = data.items || [];
      if (state.page === 'market' && state.marketTab === 'my') renderMyMarketItems();
    } catch (err) {
      if (state.page === 'market') toast(errorText(err), 'err');
    }
  }
  function renderMyMarketItems() {
    const grid = $('#my-market-grid');
    if (!grid) return;
    grid.innerHTML = state.marketMyItems.length
      ? state.marketMyItems
          .map(
            (item) => `<article class="item-card">
<div class="item-top">
<div class="item-tile">${glyph(glyphFor(item.name))}</div>
<div class="item-info">
<div class="item-name">${esc(item.name)}</div>
<div class="item-by">${esc(t('market.quantity', item.quantity))}</div>
</div>
</div>
<div class="item-foot">
<div><div class="price">${esc(money(item.price))}</div></div>
<button class="btn btn-ghost btn-sm" type="button" data-action="offshelf" data-id="${esc(item.id)}">${esc(t('market.offshelf'))}</button>
</div>
</article>`,
          )
          .join('')
      : `<div class="empty">${esc(t('market.myEmpty'))}</div>`;
    $$('[data-action="offshelf"]', grid).forEach((btn) =>
      btn.addEventListener('click', () => offshelfListing(btn.dataset.id)),
    );
  }
  async function loadInventory() {
    try {
      const data = await api('/api/market/inventory');
      state.marketInventory = data.items || [];
    } catch (err) {
      state.marketInventory = [];
    }
    ['#sell-slot', '#wanted-slot', '#auction-slot', '#store-upload-slot'].forEach((sel) => {
      const el = $(sel);
      if (el) el.innerHTML = inventoryOptions();
    });
  }
  async function submitSellItem(event) {
    event.preventDefault();
    const slotEl = $('#sell-slot');
    const opt = slotEl && slotEl.selectedOptions[0];
    const slot = Number(slotEl ? slotEl.value : -1);
    const name = ($('#sell-name')?.value || '').trim() || (opt ? opt.dataset.name : '');
    const price = Number(($('#sell-price')?.value || '').trim());
    const introduce = ($('#sell-introduce')?.value || '').trim();
    if (!Number.isInteger(slot) || slot < 0 || !name || !Number.isInteger(price) || price < 1)
      return toast(t('error.invalid_argument'), 'err');
    try {
      await api('/api/market/items', {
        method: 'POST',
        headers: { 'Idempotency-Key': idemKey() },
        body: { slot, name, icon: (opt && opt.dataset.type) || 'minecraft:chest', introduce, price },
      });
      toast(t('market.sellSuccess'), 'ok');
      $('#sell-name').value = '';
      $('#sell-price').value = '';
      $('#sell-introduce').value = '';
      loadMyMarketItems();
      loadInventory();
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function offshelfListing(id) {
    try {
      await api(`/api/market/items/${encodeURIComponent(id)}/offshelf`, {
        method: 'POST',
        headers: { 'Idempotency-Key': idemKey() },
        body: {},
      });
      toast(t('market.offshelfSuccess'), 'ok');
      loadMyMarketItems();
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function loadAllStores() {
    try {
      const data = await api('/api/market/stores/all');
      state.marketStoreList = data.stores || [];
      if (state.page === 'market' && state.marketTab === 'stores') renderAllStores();
    } catch (err) {
      if (state.page === 'market') toast(errorText(err), 'err');
    }
  }
  function renderAllStores() {
    const list = $('#store-list');
    if (!list) return;
    const count = $('#market-count');
    if (count) count.textContent = String(state.marketStoreList.length);
    list.innerHTML = state.marketStoreList.length
      ? state.marketStoreList
          .map(
            (store) => `<div class="store-card">
<div class="item-tile">${icon('bag')}</div>
<div class="store-main"><div class="store-name">${esc(store.name)}</div><div class="store-desc">${esc(store.introduce)}</div></div>
<div class="store-stats"><span class="store-stat">${esc(t('market.owner', store.owner))}</span></div>
<button class="btn btn-ghost btn-sm" type="button" data-store-id="${esc(store.id)}">${esc(t('market.viewStore'))}</button>
</div>`,
          )
          .join('')
      : `<div class="empty">${esc(t('market.noStores'))}</div>`;
    $$('[data-store-id]', list).forEach((btn) =>
      btn.addEventListener('click', () => loadStoreDetail(btn.dataset.storeId)),
    );
  }
  async function loadStoreDetail(id) {
    try {
      const [detail, reviews] = await Promise.all([
        api(`/api/market/stores/${encodeURIComponent(id)}/items`),
        api(`/api/market/stores/${encodeURIComponent(id)}/reviews`),
      ]);
      state.marketStoreDetail = detail;
      state.marketStoreReviews = reviews.reviews || [];
      if (state.page === 'market' && state.marketTab === 'stores') renderStoreDetail();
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
    const items = (detail.items || [])
      .map(
        (item) => `<div class="store-card">
<div class="store-main"><div class="store-name">${esc(item.name)}</div><div class="store-desc">${esc(item.introduce)}</div></div>
<div class="store-stats"><span class="store-stat">${esc(money(item.price))}</span></div>
<input class="input input-sm store-count" type="number" min="1" value="1" data-role="buy-count">
<button class="btn btn-ghost btn-sm" type="button" data-store-buy="${esc(item.id)}">${esc(t('market.buy'))}</button>
<button class="btn btn-ghost btn-sm" type="button" data-store-offshelf="${esc(item.id)}">${esc(t('market.offshelf'))}</button>
</div>`,
      )
      .join('');
    const reviews = state.marketStoreReviews.length
      ? state.marketStoreReviews
          .map(
            (review) => `<div class="store-card">
<div class="store-main"><div class="store-name">${esc(review.buyerName)} · ${esc(review.rating)}★</div><div class="store-desc">${esc(review.content)}</div></div>
</div>`,
          )
          .join('')
      : `<div class="empty">${esc(t('market.noReviews'))}</div>`;
    root.innerHTML = `<section class="card store-detail-card">
<div class="card-head"><div><div class="card-title">${esc(store.name || store.id)}</div><div class="card-sub">${esc(t('market.owner', store.owner || ''))}</div></div></div>
<div class="card-body stack">
<div class="store-list">${items || `<div class="empty">${esc(t('market.noStoreItems'))}</div>`}</div>
<form class="market-form" id="store-upload-form">
<div class="field"><label class="field-label">${esc(t('market.inventory'))}</label><div class="select-wrap"><select class="select" id="store-upload-slot">${inventoryOptions()}</select></div></div>
<div class="field"><label class="field-label">${esc(t('market.itemName'))}</label><input class="input" id="store-upload-name" maxlength="64"></div>
<div class="field"><label class="field-label">${esc(t('market.priceLabel'))}</label><input class="input" id="store-upload-price" inputmode="numeric"></div>
<div class="field"><label class="field-label">${esc(t('market.introduce'))}</label><input class="input" id="store-upload-introduce" maxlength="256"></div>
<button class="btn btn-primary" type="submit">${esc(t('market.uploadStoreItem'))}</button>
</form>
<div class="card-title">${esc(t('market.reviews'))}</div>
<div class="store-list">${reviews}</div>
<form class="market-form" id="store-review-form">
<div class="field"><label class="field-label">${esc(t('market.rating'))}</label><select class="select" id="store-review-rating">${[5, 4, 3, 2, 1].map((n) => `<option value="${n}">${n}★</option>`).join('')}</select></div>
<div class="field"><label class="field-label">${esc(t('market.reviewContent'))}</label><input class="input" id="store-review-content" maxlength="256"></div>
<button class="btn btn-ghost" type="submit">${esc(t('market.addReview'))}</button>
</form>
</div>
</section>`;
    $$('[data-store-buy]', root).forEach((btn) =>
      btn.addEventListener('click', () => {
        const input = btn.parentElement.querySelector('[data-role="buy-count"]');
        buyStoreItem(btn.dataset.storeBuy, Number(input ? input.value : 1));
      }),
    );
    $$('[data-store-offshelf]', root).forEach((btn) =>
      btn.addEventListener('click', () => offshelfStoreItem(btn.dataset.storeOffshelf)),
    );
    $('#store-upload-form')?.addEventListener('submit', submitUploadStoreItem);
    $('#store-review-form')?.addEventListener('submit', submitStoreReview);
  }
  async function submitCreateStore(event) {
    event.preventDefault();
    const name = ($('#store-name')?.value || '').trim();
    if (!name) return toast(t('error.invalid_argument'), 'err');
    try {
      await api('/api/market/stores', {
        method: 'POST',
        headers: { 'Idempotency-Key': idemKey() },
        body: {
          name,
          icon: ($('#store-icon')?.value || '').trim() || 'minecraft:chest',
          introduce: ($('#store-introduce')?.value || '').trim(),
        },
      });
      toast(t('market.storeCreateSuccess'), 'ok');
      $('#store-create-form').hidden = true;
      loadAllStores();
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function dissolveStore() {
    try {
      await api('/api/market/stores', {
        method: 'DELETE',
        headers: { 'Idempotency-Key': idemKey() },
        body: {},
      });
      toast(t('market.storeDissolveSuccess'), 'ok');
      state.marketStoreDetail = null;
      renderStoreDetail();
      loadAllStores();
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function submitUploadStoreItem(event) {
    event.preventDefault();
    const slotEl = $('#store-upload-slot');
    const opt = slotEl && slotEl.selectedOptions[0];
    const slot = Number(slotEl ? slotEl.value : -1);
    const name = ($('#store-upload-name')?.value || '').trim() || (opt ? opt.dataset.name : '');
    const price = Number(($('#store-upload-price')?.value || '').trim());
    if (!Number.isInteger(slot) || slot < 0 || !name || !Number.isInteger(price) || price < 1)
      return toast(t('error.invalid_argument'), 'err');
    try {
      await api('/api/market/stores/items', {
        method: 'POST',
        headers: { 'Idempotency-Key': idemKey() },
        body: {
          slot,
          name,
          icon: (opt && opt.dataset.type) || 'minecraft:chest',
          introduce: ($('#store-upload-introduce')?.value || '').trim(),
          price,
        },
      });
      toast(t('market.uploadSuccess'), 'ok');
      loadStoreDetail(state.marketStoreDetail.store.id);
      loadInventory();
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function buyStoreItem(id, count) {
    if (!Number.isInteger(count) || count < 1) return toast(t('error.invalid_argument'), 'err');
    try {
      await api(`/api/market/stores/items/${encodeURIComponent(id)}/buy`, {
        method: 'POST',
        headers: { 'Idempotency-Key': idemKey() },
        body: { count },
      });
      toast(t('market.storeBuySuccess'), 'ok');
      loadStoreDetail(state.marketStoreDetail.store.id);
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function offshelfStoreItem(id) {
    try {
      await api(`/api/market/stores/items/${encodeURIComponent(id)}/offshelf`, {
        method: 'POST',
        headers: { 'Idempotency-Key': idemKey() },
        body: {},
      });
      toast(t('market.offshelfSuccess'), 'ok');
      loadStoreDetail(state.marketStoreDetail.store.id);
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function submitStoreReview(event) {
    event.preventDefault();
    const storeId = state.marketStoreDetail && state.marketStoreDetail.store ? state.marketStoreDetail.store.id : '';
    if (!storeId) return;
    const content = ($('#store-review-content')?.value || '').trim();
    if (!content) return toast(t('error.invalid_argument'), 'err');
    try {
      await api(`/api/market/stores/${encodeURIComponent(storeId)}/reviews`, {
        method: 'POST',
        headers: { 'Idempotency-Key': idemKey() },
        body: { rating: Number($('#store-review-rating')?.value || 5), content },
      });
      toast(t('market.reviewSuccess'), 'ok');
      $('#store-review-content').value = '';
      loadStoreDetail(storeId);
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function loadWanted() {
    try {
      const data = await api('/api/market/wanted');
      state.marketWanted = data.orders || [];
      if (state.page === 'market' && state.marketTab === 'wanted') renderWanted();
    } catch (err) {
      if (state.page === 'market') toast(errorText(err), 'err');
    }
  }
  function renderWanted() {
    const list = $('#wanted-list');
    if (!list) return;
    list.innerHTML = state.marketWanted.length
      ? state.marketWanted
          .map(
            (order) => `<article class="item-card">
<div class="item-top"><div class="item-tile">${glyph(glyphFor(order.itemName))}</div><div class="item-info"><div class="item-name">${esc(order.itemName)}</div><div class="item-by">${esc(order.buyerName)} · ${esc(money(order.unitPrice))} × ${esc(order.amountTotal - order.amountFilled)}</div></div></div>
<div class="item-foot">
<input class="input input-sm store-count" type="number" min="1" value="1" data-role="wanted-amount">
<button class="btn btn-ghost btn-sm" type="button" data-wanted-fill="${esc(order.id)}">${esc(t('market.fill'))}</button>
<button class="btn btn-ghost btn-sm" type="button" data-wanted-cancel="${esc(order.id)}">${esc(t('market.cancel'))}</button>
</div>
</article>`,
          )
          .join('')
      : `<div class="empty">${esc(t('market.noWanted'))}</div>`;
    $$('[data-wanted-fill]', list).forEach((btn) =>
      btn.addEventListener('click', () => {
        const input = btn.parentElement.querySelector('[data-role="wanted-amount"]');
        fillWanted(btn.dataset.wantedFill, Number(input ? input.value : 1));
      }),
    );
    $$('[data-wanted-cancel]', list).forEach((btn) =>
      btn.addEventListener('click', () => cancelWanted(btn.dataset.wantedCancel)),
    );
  }
  async function submitCreateWanted(event) {
    event.preventDefault();
    const slotEl = $('#wanted-slot');
    const opt = slotEl && slotEl.selectedOptions[0];
    const slot = Number(slotEl ? slotEl.value : -1);
    const name = ($('#wanted-name')?.value || '').trim() || (opt ? opt.dataset.name : '');
    const unitPrice = Number(($('#wanted-price')?.value || '').trim());
    const amount = Number(($('#wanted-amount')?.value || '').trim());
    if (
      !Number.isInteger(slot) ||
      slot < 0 ||
      !name ||
      !Number.isInteger(unitPrice) ||
      unitPrice < 1 ||
      !Number.isInteger(amount) ||
      amount < 1
    )
      return toast(t('error.invalid_argument'), 'err');
    try {
      await api('/api/market/wanted', {
        method: 'POST',
        headers: { 'Idempotency-Key': idemKey() },
        body: { slot, name, unitPrice, amount },
      });
      toast(t('market.wantedCreateSuccess'), 'ok');
      loadWanted();
      loadInventory();
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function fillWanted(id, amount) {
    if (!Number.isInteger(amount) || amount < 1) return toast(t('error.invalid_argument'), 'err');
    try {
      await api(`/api/market/wanted/${encodeURIComponent(id)}/fill`, {
        method: 'POST',
        headers: { 'Idempotency-Key': idemKey() },
        body: { amount },
      });
      toast(t('market.fillSuccess'), 'ok');
      loadWanted();
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function cancelWanted(id) {
    try {
      await api(`/api/market/wanted/${encodeURIComponent(id)}/cancel`, {
        method: 'POST',
        headers: { 'Idempotency-Key': idemKey() },
        body: {},
      });
      toast(t('market.cancelSuccess'), 'ok');
      loadWanted();
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function loadAuctions() {
    try {
      const data = await api('/api/market/auctions');
      state.marketAuctions = data.auctions || [];
      if (state.page === 'market' && state.marketTab === 'auctions') renderAuctions();
    } catch (err) {
      if (state.page === 'market') toast(errorText(err), 'err');
    }
  }
  function renderAuctions() {
    const list = $('#auction-list');
    if (!list) return;
    list.innerHTML = state.marketAuctions.length
      ? state.marketAuctions
          .map(
            (order) => `<article class="item-card">
<div class="item-top"><div class="item-tile">${glyph(glyphFor(order.itemName))}</div><div class="item-info"><div class="item-name">${esc(order.itemName)}</div><div class="item-by">${esc(order.sellerName)} · ${esc(money(order.currentPrice || order.startPrice))} · ${esc(t('market.bids', order.bidCount))}</div></div></div>
<div class="item-foot">
<input class="input input-sm store-count" type="number" min="1" value="${esc(order.currentPrice || order.startPrice)}" data-role="bid-price">
<button class="btn btn-ghost btn-sm" type="button" data-auction-bid="${esc(order.id)}">${esc(t('market.bid'))}</button>
</div>
</article>`,
          )
          .join('')
      : `<div class="empty">${esc(t('market.noAuctions'))}</div>`;
    $$('[data-auction-bid]', list).forEach((btn) =>
      btn.addEventListener('click', () => {
        const input = btn.parentElement.querySelector('[data-role="bid-price"]');
        bidAuction(btn.dataset.auctionBid, Number(input ? input.value : 0));
      }),
    );
  }
  async function submitCreateAuction(event) {
    event.preventDefault();
    const slotEl = $('#auction-slot');
    const opt = slotEl && slotEl.selectedOptions[0];
    const slot = Number(slotEl ? slotEl.value : -1);
    const name = ($('#auction-name')?.value || '').trim() || (opt ? opt.dataset.name : '');
    const startPrice = Number(($('#auction-price')?.value || '').trim());
    const durationSeconds = Number(($('#auction-duration')?.value || '').trim());
    if (
      !Number.isInteger(slot) ||
      slot < 0 ||
      !name ||
      !Number.isInteger(startPrice) ||
      startPrice < 1 ||
      !Number.isInteger(durationSeconds) ||
      durationSeconds < 60
    )
      return toast(t('error.invalid_argument'), 'err');
    try {
      await api('/api/market/auctions', {
        method: 'POST',
        headers: { 'Idempotency-Key': idemKey() },
        body: { slot, name, startPrice, durationSeconds },
      });
      toast(t('market.auctionCreateSuccess'), 'ok');
      loadAuctions();
      loadInventory();
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function bidAuction(id, price) {
    if (!Number.isInteger(price) || price < 1) return toast(t('error.invalid_argument'), 'err');
    try {
      await api(`/api/market/auctions/${encodeURIComponent(id)}/bid`, {
        method: 'POST',
        headers: { 'Idempotency-Key': idemKey() },
        body: { price },
      });
      toast(t('market.bidSuccess'), 'ok');
      loadAuctions();
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function submitQuote(event) {
    event.preventDefault();
    const item = ($('#quote-item')?.value || '').trim();
    if (!item) return;
    try {
      const data = await api(`/api/market/quote?item=${encodeURIComponent(item)}`);
      state.marketQuote = data;
      renderQuote();
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  function renderQuote() {
    const root = $('#quote-result');
    if (!root) return;
    const q = state.marketQuote;
    if (!q) {
      root.innerHTML = '';
      return;
    }
    root.innerHTML = q.found
      ? `<div class="card"><div class="card-body kv-list">
<div class="kv"><span>${esc(t('market.quoteItem', q.item))}</span><b>${esc(money(q.lastPrice))}</b></div>
<div class="kv"><span>7D</span><b>${esc(money(q.avg7d))}</b></div>
<div class="kv"><span>30D</span><b>${esc(money(q.avg30d))} (${esc(money(q.min30d))} - ${esc(money(q.max30d))})</b></div>
<div class="kv"><span>${esc(t('market.trades30d'))}</span><b>${esc(q.count30d)}</b></div>
</div></div>`
      : `<div class="empty">${esc(t('market.noQuote'))}</div>`;
  }
  async function loadReport() {
    try {
      const data = await api('/api/market/report?days=7');
      state.marketReport = data;
      if (state.page === 'market' && state.marketTab === 'quote') renderReport();
    } catch (err) {
      if (state.page === 'market') toast(errorText(err), 'err');
    }
  }
  function renderReport() {
    const root = $('#report-result');
    if (!root) return;
    const r = state.marketReport;
    if (!r) {
      root.innerHTML = '';
      return;
    }
    const top = (rows) =>
      (rows || [])
        .map((row) => `<div class="kv"><span>${esc(row.name)}</span><b>${esc(money(row.value))}</b></div>`)
        .join('') || `<div class="empty">${esc(t('common.empty'))}</div>`;
    root.innerHTML = `<div class="card"><div class="card-body stack">
<div class="kv-list">
<div class="kv"><span>${esc(t('market.reportCount'))}</span><b>${esc(r.count)}</b></div>
<div class="kv"><span>${esc(t('market.reportTurnover'))}</span><b>${esc(money(r.turnover))}</b></div>
<div class="kv"><span>${esc(t('market.reportTax'))}</span><b>${esc(money(r.tax))}</b></div>
<div class="kv"><span>${esc(t('market.reportSellers'))}</span><b>${esc(r.activeSellers)}</b></div>
</div>
<div class="card-sub">${esc(t('market.topVolume'))}</div>
<div class="kv-list">${top(r.topVolume)}</div>
<div class="card-sub">${esc(t('market.topTurnover'))}</div>
<div class="kv-list">${top(r.topTurnover)}</div>
</div></div>`;
  }
  function renderChat() {
    const view = $('#view');
    const canSend = !!state.session.modules.chat;
    const maxLength = Number(state.session.config.chatMaxLength || 256);
    view.innerHTML = `${pageHead(t('chat.title'), t('chat.sub'))}
<section class="card chat-card">
<div class="chat-main">
<div class="chat-head"><div class="chat-title">${esc(t('chat.title'))}</div><span class="chat-head-note" id="chat-hint">${esc(t('chat.hint'))}</span></div>
<div class="chat-stream" id="chat-stream"></div>
${
  canSend
    ? `<form class="chat-composer" id="chat-form">
<div class="composer-box">
<textarea id="chat-input" rows="1" maxlength="${esc(maxLength)}" placeholder="${esc(t('chat.placeholder'))}" aria-label="${esc(t('chat.placeholder'))}"></textarea>
<div class="composer-bar">
<span class="composer-hint">${esc(t('chat.hint'))}</span>
<div class="composer-right">
<span class="composer-count" id="chat-count">0 / ${esc(maxLength)}</span>
<button class="send-btn" type="submit" id="chat-send" aria-label="${esc(t('chat.send'))}" disabled>${icon('send')}</button>
</div>
</div>
</div>
</form>`
    : `<div class="card-body"><div class="hint">${esc(t('error.module_disabled'))}</div></div>`
}
</div>
<aside class="chat-side">
<div class="side-title">${esc(t('chat.online'))} <span id="chat-online-count">${esc(state.online)}</span></div>
<div class="online-list" id="chat-online"></div>
</aside>
</section>`;
    renderChatStream();
    renderChatOnline();
    const form = $('#chat-form');
    const input = $('#chat-input');
    if (form && input) {
      const count = $('#chat-count');
      const button = $('#chat-send');
      const update = () => {
        const length = Array.from(input.value).length;
        if (count) count.textContent = t('chat.count', length, maxLength);
        if (button) button.disabled = input.value.trim().length === 0 || length > maxLength;
      };
      input.addEventListener('input', update);
      input.addEventListener('keydown', (event) => {
        if (event.key === 'Enter' && !event.shiftKey) {
          event.preventDefault();
          if (!button.disabled) form.requestSubmit();
        }
      });
      form.addEventListener('submit', async (event) => {
        event.preventDefault();
        const content = input.value.trim();
        if (!content) return;
        try {
          const data = await api('/api/chat/messages', { method: 'POST', body: { content } });
          input.value = '';
          update();
          if (data && data.message) appendChat(data.message);
        } catch (err) {
          toast(errorText(err), 'err');
        }
      });
      update();
    }
    loadChat(true);
  }
  function renderChatStream() {
    const stream = $('#chat-stream');
    if (!stream) return;
    stream.innerHTML = state.chat.length
      ? state.chat
          .map((message) => {
            const me = state.session && message.uuid === state.session.player.uuid;
            return `<div class="msg ${me ? 'me' : ''}">
${avatar(message.name)}
<div class="msg-body">
<div class="msg-meta"><span class="msg-name">${esc(message.name)}</span><span class="msg-time">${esc(timeShort(message.time))}</span></div>
<div class="msg-text">${esc(message.content)}</div>
</div>
</div>`;
          })
          .join('')
      : `<div class="empty">${esc(t('chat.empty'))}</div>`;
    stream.scrollTop = stream.scrollHeight;
  }
  function renderChatOnline() {
    const list = $('#chat-online');
    const count = $('#chat-online-count');
    if (count) count.textContent = String(state.online);
    if (!list) return;
    if (!state.onlineNames.length) {
      list.innerHTML = `<div class="empty">${esc(t('chat.onlineEmpty'))}</div>`;
      return;
    }
    list.innerHTML = state.onlineNames
      .map(
        (name) =>
          `<div class="online-row">${avatar(name)}<span class="online-name">${esc(name)}</span><span class="online-state">${icon('check')}</span></div>`,
      )
      .join('');
  }
  async function loadChat(reset) {
    try {
      const query = new URLSearchParams({ limit: '50' });
      if (!reset && state.chatBefore) query.set('before', state.chatBefore);
      const data = await api(`/api/chat/history?${query.toString()}`);
      const messages = data.messages || [];
      if (reset) state.chat = messages;
      else state.chat = messages.concat(state.chat);
      state.chatBefore = messages.length ? messages[0].id : '';
      state.chatHasMore = !!data.hasMore;
      if (state.page === 'chat') renderChatStream();
    } catch (err) {
      if (state.page === 'chat') toast(errorText(err), 'err');
    }
  }
  function appendChat(message) {
    if (!message || state.chat.some((item) => item.id === message.id)) return;
    state.chat.push(message);
    if (state.chat.length > 200) state.chat.shift();
    if (state.page === 'chat') renderChatStream();
  }
  function renderRanking() {
    const view = $('#view');
    view.innerHTML = `${pageHead(t('ranking.title'), t('ranking.sub'))}
<section class="card">
<div class="card-head"><div class="seg" id="rank-tabs">
<button type="button" data-tab="wealth" class="active">${esc(t('ranking.wealth'))}</button>
<button type="button" data-tab="stores">${esc(t('ranking.stores'))}</button>
</div></div>
<div id="rank-body"></div>
</section>`;
    $$('#rank-tabs button').forEach((btn) =>
      btn.addEventListener('click', () => {
        $$('#rank-tabs button').forEach((node) => node.classList.toggle('active', node === btn));
        if (btn.dataset.tab === 'wealth') loadWealthRanking();
        else loadStoreRanking();
      }),
    );
    loadWealthRanking();
  }
  function applyRankWidths() {
    $$('[data-pct]').forEach((node) => {
      const value = Math.max(0, Math.min(100, Number(node.dataset.pct) || 0));
      node.style.setProperty('width', `${value}%`);
    });
  }
  async function loadWealthRanking() {
    const body = $('#rank-body');
    if (!body) return;
    body.innerHTML = `<div class="empty">${esc(t('common.loading'))}</div>`;
    try {
      const data = await api('/api/ranking/wealth');
      const entries = data.entries || [];
      state.wealthRanking = entries;
      if (!entries.length) {
        body.innerHTML = `<div class="empty">${esc(t('ranking.empty'))}</div>`;
        return;
      }
      const max = Math.max(1, ...entries.map((entry) => Number(entry.balance || 0)));
      const me = state.session.player.name;
      body.innerHTML = `<div class="rank-list">${entries
        .map(
          (entry) => `<div class="rank-row ${entry.name === me ? 'me' : ''}">
<span class="rank-no">${esc(entry.rank)}</span>
${avatar(entry.name)}
<div class="rank-main"><div class="rank-name">${esc(entry.name)}</div><div class="rank-bar"><i class="rank-fill" data-pct="${esc((Number(entry.balance || 0) / max) * 100)}"></i></div></div>
<span class="rank-value mono">${esc(money(entry.balance))}</span>
</div>`,
        )
        .join('')}</div>`;
      applyRankWidths();
    } catch (err) {
      body.innerHTML = `<div class="empty">${esc(errorText(err))}</div>`;
    }
  }
  async function loadStoreRanking() {
    const body = $('#rank-body');
    if (!body) return;
    body.innerHTML = `<div class="empty">${esc(t('common.loading'))}</div>`;
    try {
      const data = await api('/api/ranking/stores');
      const stores = data.stores || [];
      state.storeRanking = stores;
      if (!stores.length) {
        body.innerHTML = `<div class="empty">${esc(t('ranking.empty'))}</div>`;
        return;
      }
      body.innerHTML = `<div class="store-list">${stores
        .map(
          (store) => `<div class="store-card">
<span class="rank-no">${esc(store.rank)}</span>
<div class="item-tile">${icon('bag')}</div>
<div class="store-main"><div class="store-name">${esc(store.name)}</div><div class="store-desc">${esc(store.introduce)}</div></div>
<div class="store-stats"><span class="store-stat">${esc(t('market.owner', store.owner))}</span></div>
</div>`,
        )
        .join('')}</div>`;
    } catch (err) {
      body.innerHTML = `<div class="empty">${esc(errorText(err))}</div>`;
    }
  }
  async function renderNotices() {
    const view = $('#view');
    view.innerHTML = `${pageHead(t('notice.title'), t('notice.sub'))}<div class="stack" id="notice-list"><div class="empty">${esc(t('common.loading'))}</div></div>`;
    try {
      const data = await api('/api/notices');
      state.notices = data.notices || [];
      const list = $('#notice-list');
      if (!list) return;
      list.innerHTML = state.notices.length
        ? state.notices
            .map(
              (item) => `<section class="card notice-card">
<div class="card-head"><div><div class="card-title">${esc(item.title || item.id)}</div><div class="card-sub">${esc(t('notice.priority', item.priority || 0))}</div></div>${
                item.popup ? `<span class="tag tag-green">${esc(t('notice.popup'))}</span>` : ''
              }</div>
<div class="card-body notice-content">${(item.content || []).map((line) => `<p>${esc(line)}</p>`).join('') || `<div class="empty">${esc(t('notice.emptyContent'))}</div>`}</div>
</section>`,
            )
            .join('')
        : `<div class="card"><div class="empty">${esc(t('notice.empty'))}</div></div>`;
    } catch (err) {
      const list = $('#notice-list');
      if (list) list.innerHTML = `<div class="card"><div class="empty">${esc(errorText(err))}</div></div>`;
    }
  }
  async function renderAdmin() {
    const view = $('#view');
    view.innerHTML = `${pageHead(t('admin.title'), t('admin.sub'))}
<section class="card">
<div class="card-head"><div><div class="card-title">${esc(t('admin.sessions'))}</div><div class="card-sub">${esc(t('admin.sessionsSub'))}</div></div></div>
<div id="admin-sessions" class="ledger"><div class="empty">${esc(t('common.loading'))}</div></div>
</section>
<section class="card">
<div class="card-head"><div><div class="card-title">${esc(t('admin.audit'))}</div><div class="card-sub">${esc(t('admin.auditSub'))}</div></div></div>
<div id="admin-audit" class="ledger"><div class="empty">${esc(t('common.loading'))}</div></div>
<div class="card-body"><button class="btn btn-ghost btn-block" type="button" id="admin-audit-more" hidden>${esc(t('common.more'))}</button></div>
</section>`;
    $('#admin-audit-more').addEventListener('click', () => loadAdminAudit(false));
    await Promise.all([loadAdminSessions(), loadAdminAudit(true)]);
  }
  async function loadAdminSessions() {
    const target = $('#admin-sessions');
    if (!target) return;
    try {
      const data = await api('/api/admin/sessions');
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
        (s) => `<div class="ledger-row">
<span class="ticon ${s.online ? 'green' : 'gray'}">${icon('shield')}</span>
<div class="ledger-main">
<div class="ledger-title">${esc(s.name)}${s.admin ? ` <span class="tag tag-amber">${esc(t('admin.adminTag'))}</span>` : ''}</div>
<div class="ledger-meta">${esc(s.uuid)} · ${esc(t('admin.sessionMeta', dateTime(s.createdAt), dateTime(s.expireAt), dateTime(s.lastSeenAt)))}</div>
</div>
<button class="btn btn-ghost btn-sm" type="button" data-revoke-player="${esc(s.uuid)}" data-player="${esc(s.name)}">${esc(t('admin.revokeAll'))}</button>
<button class="btn btn-sm" type="button" data-revoke-session="${esc(s.id)}" data-player="${esc(s.name)}">${esc(t('admin.revoke'))}</button>
</div>`,
      )
      .join('');
    $$('[data-revoke-session]', target).forEach((btn) =>
      btn.addEventListener('click', () => {
        openModal({
          title: t('admin.revokeTitle'),
          desc: t('admin.revokeDesc', btn.dataset.player),
          confirmText: t('admin.revoke'),
          onConfirm: () => revokeSession(btn.dataset.revokeSession),
        });
      }),
    );
    $$('[data-revoke-player]', target).forEach((btn) =>
      btn.addEventListener('click', () => {
        openModal({
          title: t('admin.revokePlayerTitle'),
          desc: t('admin.revokePlayerDesc', btn.dataset.player),
          confirmText: t('admin.revokeAll'),
          onConfirm: () => revokePlayer(btn.dataset.revokePlayer),
        });
      }),
    );
  }
  async function revokeSession(id) {
    try {
      await api(`/api/admin/sessions/${encodeURIComponent(id)}/revoke`, { method: 'POST', body: {} });
      toast(t('admin.revoked'), 'ok');
      await Promise.all([loadAdminSessions(), loadAdminAudit(true)]);
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function revokePlayer(uuid) {
    try {
      await api(`/api/admin/players/${encodeURIComponent(uuid)}/revoke`, { method: 'POST', body: {} });
      toast(t('admin.revoked'), 'ok');
      await Promise.all([loadAdminSessions(), loadAdminAudit(true)]);
    } catch (err) {
      toast(errorText(err), 'err');
    }
  }
  async function loadAdminAudit(reset) {
    const target = $('#admin-audit');
    if (!target) return;
    try {
      const query = new URLSearchParams({ limit: '50' });
      if (!reset && state.adminAuditCursor) query.set('before', state.adminAuditCursor);
      const data = await api(`/api/admin/audit?${query.toString()}`);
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
    const view = $('#view');
    const session = state.session;
    const modules = session.modules;
    const rows = ['wallet', 'transfer', 'bank', 'market', 'chat', 'notice']
      .map(
        (key) => `<div class="setting-row">
<div class="setting-main"><div class="setting-label">${esc(t(`settings.module.${key}`))}</div></div>
<div class="setting-value"><span class="tag ${modules[key] ? 'tag-green' : 'tag-gray'}">${esc(t(modules[key] ? 'settings.enabled' : 'settings.disabled'))}</span></div>
</div>`,
      )
      .join('');
    view.innerHTML = `${pageHead(t('settings.title'), t('settings.sub'))}
<div class="two-col">
<section class="card">
<div class="card-head"><div class="card-title">${esc(t('settings.account'))}</div></div>
<div class="card-body">
<div class="profile">
${avatar(session.player.name, 'lg')}
<div class="profile-meta"><span class="profile-name">${esc(session.player.name)}</span><span class="profile-sub">${esc(session.player.uuid)}</span></div>
</div>
<div class="kv-list">
<div class="kv"><span>${esc(t('settings.status'))}</span><b>${esc(t(session.online ? 'settings.online' : 'settings.offline'))}</b></div>
<div class="kv"><span>${esc(t('settings.uuid'))}</span><b class="mono">${esc(session.player.uuid)}</b></div>
</div>
<div class="hint">${esc(t('settings.expires', dateTime(session.expiresAt)))}</div>
</div>
</section>
<div class="stack">
<section class="card">
<div class="card-head"><div class="card-title">${esc(t('settings.language'))}</div></div>
<div class="card-body">
<div class="select-wrap"><select class="select" id="lang-select">
<option value="zh_CN" ${state.lang === 'zh_CN' ? 'selected' : ''}>${esc(t('settings.lang.zh'))}</option>
<option value="en_US" ${state.lang === 'en_US' ? 'selected' : ''}>${esc(t('settings.lang.en'))}</option>
</select></div>
</div>
</section>
<section class="card">
<div class="card-head"><div class="card-title">${esc(t('settings.modules'))}</div></div>
${rows}
</section>
<section class="card">
<div class="card-head"><div><div class="card-title">${esc(t('settings.logout'))}</div><div class="card-sub">${esc(t('settings.logoutDesc'))}</div></div></div>
<div class="card-body"><button class="btn btn-danger btn-block" type="button" id="settings-logout">${esc(t('settings.logout'))}</button></div>
</section>
</div>
</div>`;
    $('#lang-select').addEventListener('change', async (event) => {
      const lang = event.target.value;
      localStorage.setItem('loi_lang', lang);
      await loadDict(lang);
      applyStaticI18n();
      navigate('settings');
    });
    $('#settings-logout').addEventListener('click', () =>
      openModal({
        title: t('settings.logout'),
        desc: t('settings.logoutDesc'),
        confirmText: t('settings.logoutOk'),
        onConfirm: doLogout,
      }),
    );
  }
  async function doLogout() {
    try {
      await api('/api/auth/logout', { method: 'POST', body: {} });
    } catch (err) {
      /* ignore */
    }
    closeWs();
    state.session = null;
    state.ledger = [];
    state.marketItems = [];
    state.chat = [];
    showBind();
  }
  function expireSession() {
    closeWs();
    state.session = null;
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
      handleWsEvent(payload.event, payload.data);
    });
    socket.addEventListener('close', () => {
      if (state.wsPing) {
        clearInterval(state.wsPing);
        state.wsPing = null;
      }
      if (state.ws === socket) state.ws = null;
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
      appendChat(data);
    } else if (event === 'presence') {
      state.online = Number(data.online || 0);
      state.onlineNames = Array.isArray(data.players) ? data.players : [];
      updateTopbar();
      if (state.page === 'chat') renderChatOnline();
    } else if (event === 'wallet.transfer') {
      if (!state.session) return;
      const me = state.session.player.uuid;
      if (data.toUuid === me) toast(t('toast.transferIn', data.fromName, money(data.amount)), 'ok');
      else if (data.fromUuid === me) toast(t('toast.transferOut', data.toName, money(data.amount)), 'ok');
      else return;
      if (state.page === 'overview') renderOverview();
      else if (state.page === 'wallet') {
        loadLedger(true);
        loadOverviewQuietly();
      } else loadOverviewQuietly();
    } else if (event === 'market.sold') {
      if (!state.session) return;
      const me = state.session.player.uuid;
      if (data.buyerUuid === me || data.sellerUuid === me) {
        toast(t('toast.marketSold', data.itemName, money(data.price)), 'ok');
        if (state.page === 'market') loadMarket(true);
        loadOverviewQuietly();
      }
    } else if (event === 'delivery.queued') {
      if (!state.session) return;
      toast(t('toast.deliveryQueued', data.itemName), 'ok');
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
        if (box.value && index + 1 < boxes.length) boxes[index + 1].focus();
      });
      box.addEventListener('keydown', (event) => {
        if (event.key === 'Backspace' && !box.value && index > 0) boxes[index - 1].focus();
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
          if (boxes[index + offset]) boxes[index + offset].value = ch;
        });
        const next = boxes[Math.min(boxes.length - 1, index + text.length)];
        if (next) next.focus();
      });
    });
  }
  async function submitBind() {
    const error = $('#bind-error');
    if (error) error.textContent = '';
    const code = $$('.code-box')
      .map((box) => box.value)
      .join('')
      .trim();
    if (code.length !== $$('.code-box').length) {
      if (error) error.textContent = t('bind.error.invalid');
      return;
    }
    try {
      await api('/api/auth/bind', { method: 'POST', body: { code }, noAuthRedirect: true });
      const session = await api('/api/session');
      state.session = session;
      enterApp();
    } catch (err) {
      if (error) error.textContent = errorText(err);
    }
  }
  function bindGlobalEvents() {
    $('#bind-submit').addEventListener('click', submitBind);
    document.addEventListener('click', (event) => {
      const target = event.target instanceof Element ? event.target : null;
      const action = target ? target.closest('[data-action]') : null;
      if (!action) return;
      const name = action.dataset.action;
      if (name === 'quick-transfer') {
        if (!state.session || !state.session.modules.transfer) return;
        navigate('wallet');
      } else if (name === 'logout') {
        openModal({
          title: t('settings.logout'),
          desc: t('settings.logoutDesc'),
          confirmText: t('settings.logoutOk'),
          onConfirm: doLogout,
        });
      }
    });
    $$('#nav .nav-item').forEach((link) =>
      link.addEventListener('click', (event) => {
        event.preventDefault();
        navigate(link.dataset.page);
      }),
    );
    window.addEventListener('hashchange', () => {
      const page = location.hash.replace('#/', '') || 'overview';
      if (state.session && page !== state.page) navigate(page);
    });
  }
  async function boot() {
    state.lang =
      localStorage.getItem('loi_lang') ||
      (navigator.language && navigator.language.startsWith('zh') ? 'zh_CN' : 'en_US');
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
