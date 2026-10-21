'use strict';
// ModHub — страница. Вся логика (GitHub, скачивание, проверка, установка) — в C++ (core/Hub.cpp, таблица hub);
// здесь только интерфейс. Правила, которые нельзя нарушать:
//   * никакого innerHTML/outerHTML/insertAdjacentHTML/eval — всё, что пришло из интернета, показывается текстом
//     (tools/hub_test/web_check.py ищет эти слова в коде и роняет проверку);
//   * ссылки наружу не открываем (страница имеет мост к игре и не должна уходить с места) — только копируем.
(function () {
  const $ = (id) => document.getElementById(id);
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
  const arr = (x) => (Array.isArray(x) ? x : []);

  // ───────────────────────── DOM-помощники ─────────────────────────
  const IMG_OK = /^https:\/\/(raw\.githubusercontent\.com|[a-z0-9-]+\.githubusercontent\.com|github\.com)\//i;
  function h(tag, attrs, ...kids) {
    const e = document.createElement(tag);
    if (attrs) {
      for (const [k, v] of Object.entries(attrs)) {
        if (v == null || v === false) continue;
        if (k === 'class') e.className = v;
        else if (k.startsWith('on') && typeof v === 'function') e.addEventListener(k.slice(2), v);
        else if (k === 'value') e.value = v;
        else if (k === 'checked' || k === 'disabled' || k === 'hidden') e[k] = !!v;
        else if (k === 'src') { if (IMG_OK.test(String(v))) e.src = v; }
        else e.setAttribute(k, v === true ? '' : String(v));
      }
    }
    add(e, kids);
    return e;
  }
  function add(e, kids) {
    for (const k of kids.flat(Infinity)) {
      if (k == null || k === false) continue;
      e.append(k instanceof Node ? k : document.createTextNode(String(k)));
    }
  }
  function clear(e) { while (e.firstChild) e.removeChild(e.firstChild); }
  function fill(e, ...kids) { clear(e); add(e, kids); return e; }

  // ───────────────────────── локализация ─────────────────────────
  let lang = 'en';
  function t(key, vars) {
    const dict = (window.I18N && (window.I18N[lang] || window.I18N.en)) || {};
    let s = dict[key];
    if (s == null) s = (window.I18N && window.I18N.en && window.I18N.en[key]) || key;
    if (vars) s = s.replace(/\{(\w+)\}/g, (_, k) => (vars[k] != null ? vars[k] : ''));
    return s;
  }
  const fmtBytes = (n) => {
    n = Number(n) || 0;
    if (n < 1024) return n + ' B';
    if (n < 1048576) return (n / 1024).toFixed(0) + ' KB';
    return (n / 1048576).toFixed(1) + ' MB';
  };
  const fmtDate = (iso) => {
    if (!iso) return '';
    const d = new Date(iso);
    return isNaN(d) ? '' : d.toLocaleDateString(({ ru: 'ru-RU', uk: 'uk-UA' })[lang] || 'en-GB', { year: 'numeric', month: 'short', day: 'numeric' });
  };
  const fmtStars = (n) => (n >= 1000 ? (n / 1000).toFixed(1) + 'k' : String(n || 0));

  // ───────────────────────── мост к игре ─────────────────────────
  class HubError extends Error {
    constructor(e) { super((e && e.message) || 'error'); this.code = (e && e.code) || 'INTERNAL'; }
  }
  async function call(method, args) {
    try {
      const r = await game.api('hub.' + method, args || {});
      return r || {};
    } catch (e) {
      return { error: { code: 'INTERNAL', message: String((e && e.message) || e) } };
    }
  }
  async function startJob(method, args) {
    const r = await call(method, args);
    if (r.error) throw new HubError(r.error);
    return r;
  }
  async function waitJob(id, onTick) {
    for (;;) {
      const s = await call('job', { id });
      if (s.error && !s.state) throw new HubError(s.error);
      if (onTick) onTick(s);
      if (s.state === 'done') return s.result;
      if (s.state === 'error' || s.state === 'cancelled') throw new HubError(s.error || { code: 'INTERNAL' });
      await sleep(120);
    }
  }
  function errText(e) {
    const code = e && e.code;
    const msg = t('err.' + code);
    const base = msg === 'err.' + code ? t('err.GENERIC') : msg;
    const detail = e && e.message ? ' — ' + e.message : '';
    return code === 'CANCELLED' ? base : base + detail;
  }

  // Ошибки: что случилось (err.КОД), что делать (errhint.КОД) и сырые подробности от C++ отдельной строкой.
  const RETRIABLE = ['NET', 'BAD_RESPONSE', 'IO'];
  function errBase(e) {
    const msg = t('err.' + (e && e.code));
    return msg === 'err.' + (e && e.code) ? t('err.GENERIC') : msg;
  }
  function errHint(e) {
    const k = 'errhint.' + (e && e.code);
    const s = t(k);
    return s === k ? '' : s;
  }

  // Без диакритики и регистра: «ё» = «е», «É» = «e». Поиск идёт здесь, а не в C++, чтобы не ходить к игре на каждую букву.
  const norm = (x) => String(x == null ? '' : x).toLowerCase().normalize('NFD').replace(/[\u0300-\u036f]/g, '');

  // Причины совместимости приходят из C++ по-английски; показываем на языке страницы.
  function compatText(reason) {
    const r = String(reason || '');
    let m = /^no version for modloader (.+)$/.exec(r);
    if (m) return t('compat.noVersion', { v: m[1] });
    m = /^needs modloader (.+), installed (.+)$/.exec(r);
    if (m) return t('compat.needsModloader', { need: m[1], have: m[2] });
    m = /^needs game (.+), installed (.+)$/.exec(r);
    if (m) return t('compat.needsGame', { need: m[1], have: m[2] });
    return r;
  }

  // Заметка обновления каталога (g_indexNote) — строка вида "index: ...; search: search: ...".
  // Разбираем на понятные причины; net = проблема связи (каталог показан из сохранённой копии).
  function parseNote(note) {
    const out = [];
    for (const part of String(note || '').split(/;\s+/)) {
      const p = part.trim();
      if (!p) continue;
      if (/^index repository not found/.test(p)) out.push({ kind: 'index404', raw: p });
      else if (/^index is not configured/.test(p)) out.push({ kind: 'indexNone', raw: p });
      else if (/not valid JSON/.test(p)) out.push({ kind: 'indexBad', raw: p });
      else if (/^index:/.test(p)) out.push({ kind: 'indexNet', net: true, raw: p });
      else if (/^search:/.test(p)) out.push({ kind: /rate limit/i.test(p) ? 'searchRate' : 'searchNet', net: !/rate limit/i.test(p), raw: p });
      else out.push({ kind: 'other', raw: p });
    }
    return out;
  }
  const NOTE_TEXT = { index404: 'net.index404', indexNone: 'net.indexNone', indexBad: 'net.indexBad', searchRate: 'net.rate', searchNet: 'net.search' };

  // Время последнего удачного обновления — память страницы (может не работать: тогда просто без даты).
  function lastOk(set) {
    try {
      if (set) localStorage.setItem('modhub.lastOk', new Date().toISOString());
      else return localStorage.getItem('modhub.lastOk') || '';
    } catch (e) { /* хранилища нет — не страшно */ }
    return '';
  }

  // ───────────────────────── состояние ─────────────────────────
  const S = {
    tab: 'catalog', config: {}, mods: [], all: [], full: null, allTags: [], installed: [], note: '', refreshError: null,
    filter: { query: '', trust: '', tag: '', status: '', sort: 'stars' }, inst: { query: '', kind: '' },
    refreshing: false, selected: null, details: {}, busy: false,
    profiles: [], activeProfile: '', profileFiles: [], profName: '', importText: '', order: { mods: [], hasOverrides: false },
  };

  // ───────────────────────── уведомления ─────────────────────────
  function toast(kind, text, ms) {
    const node = h('div', { class: 'toast ' + kind }, text);
    $('toasts').append(node);
    setTimeout(() => node.remove(), ms || 4500);
  }

  async function copy(text) {
    try { await navigator.clipboard.writeText(text); toast('ok', t('toast.copied')); }
    catch (e) { toast('ok', text, 9000); }
  }

  // ───────────────────────── общие куски ─────────────────────────
  const HUES = [28, 200, 140, 340, 260, 40, 170, 10];
  function hashOf(s) { let x = 0; for (const ch of String(s)) x = (x * 31 + ch.charCodeAt(0)) >>> 0; return x; }

  function cover(m) {
    const hue = HUES[hashOf(m.id || m.name) % HUES.length];
    const c = h('div', { class: 'cover' });
    c.style.background = 'linear-gradient(135deg, hsl(' + hue + ',45%,24%), hsl(' + ((hue + 40) % 360) + ',50%,14%))';
    c.append(h('span', { class: 'mono' }, (m.name || m.id || '?').trim().charAt(0).toUpperCase()));
    if (m.preview) c.append(h('img', { src: m.preview, alt: '', loading: 'lazy', referrerpolicy: 'no-referrer', onerror: (e) => e.target.remove() }));
    return c;
  }

  function trustBadge(trust) {
    return h('span', { class: 'badge ' + trust, title: t('trust.' + trust + '.tip') }, t('trust.' + trust));
  }

  // ───────────────────────── вкладки, шапка, подвал ─────────────────────────
  function renderTabs() {
    const updates = S.installed.filter((m) => m.updateAvailable && !m.pinned).length;
    const problems = computeProblems().length;
    const tabs = [['catalog', t('tab.catalog'), S.mods.length], ['installed', t('tab.installed'), S.installed.filter((m) => !m.builtin).length, updates, problems],
                  ['profiles', t('tab.profiles'), S.profiles.length], ['order', t('tab.order')], ['settings', t('tab.settings')]];
    fill($('tabs'), tabs.map(([id, label, n, hot, bad]) => h('button', { class: S.tab === id ? 'on' : '', role: 'tab', onclick: () => setTab(id) },
      label, n != null ? h('span', { class: 'count' + (hot ? ' hot' : '') }, hot ? '↑' + hot : n) : null,
      bad ? h('span', { class: 'count warn', title: t('prob.title', { n: bad }) }, '⚠' + bad) : null)));
    $('brand-sub').textContent = t('brand.sub');
    $('btn-refresh').title = t('refresh');
    $('btn-refresh').classList.toggle('busy', S.refreshing);
    $('btn-close').title = t('close');
    $('btn-lang').textContent = lang.toUpperCase();
    $('btn-lang').title = t('lang.switch');
  }

  function renderFooter() {
    const c = S.config || {};
    const rl = c.rateLimit && c.rateLimit.remaining != null ? t('foot.rate', { n: c.rateLimit.remaining }) : '';
    const shown = S.all.length !== S.mods.length ? t('foot.filtered', { n: S.mods.length, total: S.all.length }) : t('foot.count', { n: S.mods.length });
    $('foot-left').textContent = shown + (netProblems().length ? '   ·   ' + t('foot.offline') : '');
    $('foot-right').textContent = [rl, 'ModHub · modloader ' + (c.modloaderVersion || '')].filter(Boolean).join('   ·   ');
  }

  function renderBanner() {
    const b = $('banner');
    const c = S.config || {};
    if (c.restartPending) { b.hidden = false; b.className = 'banner'; fill(b, '⟲ ', t('banner.restart')); return; }
    if (c.inGame) { b.hidden = false; b.className = 'banner'; fill(b, 'ℹ ', t('banner.ingame')); return; }
    b.hidden = true;
  }

  function setTab(id) {
    S.tab = id;
    closeDrawer();
    for (const v of ['catalog', 'installed', 'profiles', 'order', 'settings']) $('view-' + v).hidden = v !== id;
    renderTabs();
    if (id === 'installed') renderInstalled();
    if (id === 'profiles') { renderProfiles(); loadProfiles(); }
    if (id === 'order') { renderOrder(); loadOrder(); }
    if (id === 'settings') renderSettings();
  }

  // ───────────────────────── каталог ─────────────────────────
  function renderToolbar() {
    $('q').placeholder = t('search.placeholder');
    $('link').placeholder = t('link.placeholder');
    $('btn-link').textContent = t('link.install');
    const sort = $('sort');
    fill(sort, ['stars', 'name', 'updated'].map((k) => h('option', { value: k }, t('sort.' + k))));
    sort.value = S.filter.sort;
    fill($('trust-chips'), ['', 'verified', 'community'].map((k) => h('button', {
      class: 'chip' + (S.filter.trust === k ? ' on' : ''), onclick: () => { S.filter.trust = k; loadCatalog(); },
    }, k ? t('trust.' + k) : t('filter.all'))));
    fill($('status-chips'), [['', t('filter.all')], ['new', t('status.new')], ['installed', t('status.installed')], ['updates', t('status.updates')]].map(([k, label]) => h('button', {
      class: 'chip' + (S.filter.status === k ? ' on' : ''), onclick: () => { S.filter.status = k; renderCatalog(); },
    }, label)));
    fill($('tag-chips'), S.allTags.slice(0, 18).map((tg) => h('button', {
      class: 'chip' + (S.filter.tag === tg ? ' on' : ''), onclick: () => { S.filter.tag = S.filter.tag === tg ? '' : tg; loadCatalog(); },
    }, '#' + tg)));
  }

  function modAction(m) {
    if (m.installed && m.updateAvailable)
      return h('button', { class: 'btn primary small', onclick: (e) => { e.stopPropagation(); install({ id: m.id, repo: m.repo }); } }, t('btn.update', { v: m.latest }));
    if (m.installed)
      return h('span', { class: 'badge community' }, '✓ ' + t('installed') + ' ' + (m.installedVersion || '') + (m.enabled === false ? ' · ' + t('inst.off') : ''));
    return h('button', { class: 'btn primary small', disabled: !(m.compat && m.compat.ok), onclick: (e) => { e.stopPropagation(); install({ id: m.id, repo: m.repo }); } }, t('btn.install'));
  }

  function card(m) {
    const c = cover(m);
    c.append(h('span', { class: 'badge-corner' }, trustBadge(m.trust)));
    const ok = m.compat && m.compat.ok;
    return h('div', { class: 'card' + (ok ? '' : ' incompat'), onclick: () => openDrawer(m), title: ok ? '' : compatText(m.compat && m.compat.reason) },
      c,
      h('div', { class: 'card-body' },
        h('div', { class: 'card-title' }, h('b', null, m.name), m.versions && m.versions[0] ? h('small', null, 'v' + m.versions[0].version) : null),
        h('div', { class: 'card-by' }, m.author ? t('by', { a: m.author }) : m.repo),
        h('div', { class: 'card-desc' }, m.description || t('no.description'))),
      h('div', { class: 'card-foot' },
        h('div', { class: 'grow' }, h('span', { class: 'stars' }, '★ ' + fmtStars(m.stars)), arr(m.tags).slice(0, 2).map((x) => h('span', { class: 'tag' }, '#' + x))),
        modAction(m)));
  }

  // Строка поиска: все слова должны встретиться (в названии, id, описании, авторе, репозитории, тегах, зависимостях).
  function queryScore(m, tokens) {
    if (!tokens.length) return 0;
    const name = norm(m.name) + ' ' + norm(m.id);
    const hay = name + ' ' + norm([m.description, m.repo, m.author, arr(m.tags).join(' '), arr(m.requires).join(' ')].join(' '));
    let score = 0;
    for (const tk of tokens) {
      if (hay.indexOf(tk) < 0) return -1;
      score += name.startsWith(tk) ? 3 : name.indexOf(tk) >= 0 ? 2 : 1;
    }
    return score;
  }

  function applyCatalogFilter() {
    const f = S.filter;
    const tokens = norm(f.query).split(/\s+/).filter(Boolean);
    let list = S.all.map((m, i) => ({ m, i, sc: queryScore(m, tokens) })).filter((x) => x.sc >= 0);
    if (f.status === 'new') list = list.filter((x) => !x.m.installed);
    else if (f.status === 'installed') list = list.filter((x) => x.m.installed);
    else if (f.status === 'updates') list = list.filter((x) => x.m.updateAvailable);
    // при поиске по умолчанию (звёзды) лучшие совпадения выше; остальное — порядок от игры
    if (tokens.length && f.sort === 'stars') list.sort((a, b) => b.sc - a.sc || a.i - b.i);
    S.mods = list.map((x) => x.m);
  }

  function resetFilters() {
    S.filter = { query: '', trust: '', tag: '', status: '', sort: S.filter.sort };
    $('q').value = '';
    loadCatalog();
  }

  function renderCatalog() {
    applyCatalogFilter();
    renderToolbar();
    fill($('grid'), S.mods.map(card));
    const empty = $('empty');
    empty.hidden = S.mods.length > 0;
    if (!S.mods.length) {
      if (!S.all.length) {
        fill(empty, h('b', null, t('empty.title')), S.refreshing ? t('empty.loading') : netProblems().length ? t('empty.offline') : t('empty.hint'),
          !S.refreshing && netProblems().length ? h('div', null, h('button', { class: 'btn primary', onclick: () => refresh(false) }, t('net.retry'))) : null);
      } else {
        fill(empty, h('b', null, t('empty.nomatch')), t('empty.nomatch.hint'), h('div', null, h('button', { class: 'btn', onclick: resetFilters }, t('btn.reset'))));
      }
    }
    const notice = $('notice');
    notice.hidden = !(S.config && S.config.indexIsPlaceholder);
    fill(notice, t('notice.placeholder'));
    renderOffline();
    renderTabs();
    renderFooter();
  }

  async function loadCatalog() {
    const f = S.filter;
    const r = await call('catalog', { trust: f.trust, tag: f.tag, sort: f.sort });
    if (r.error) { toast('err', errText(r.error)); return; }
    S.all = arr(r.mods);
    S.note = r.note || '';
    if (!f.trust && !f.tag) S.full = S.all;
    renderCatalog();
  }

  // Состояние связи: полоса над каталогом с понятной причиной и кнопкой «Повторить».
  function netProblems() {
    const out = parseNote((S.config && S.config.note) || S.note).filter((x) => x.net);
    if (S.refreshError && S.refreshError.code === 'NET') out.push({ kind: 'refreshNet', net: true, raw: S.refreshError.message || '' });
    return out;
  }

  function renderOffline() {
    const bar = $('offline');
    const notes = parseNote((S.config && S.config.note) || S.note).filter((x) => !x.net && x.kind !== 'other' && !(x.kind === 'index404' && S.config && S.config.indexIsPlaceholder));
    const net = netProblems();
    const rate = S.config && S.config.rateLimit && S.config.rateLimit.remaining === 0 && !notes.some((x) => x.kind === 'searchRate');
    const browserOff = typeof navigator !== 'undefined' && navigator.onLine === false;
    const lines = [];
    if (net.length || browserOff) {
      lines.push(h('b', null, t(S.all.length ? 'net.offline.saved' : 'net.offline.empty')));
      lines.push(h('div', { class: 'sub' }, t('net.offline.hint')));
      if (browserOff) lines.push(h('div', { class: 'sub' }, t('net.browserOffline')));
      const ok = lastOk();
      if (ok) lines.push(h('div', { class: 'sub' }, t('net.lastok', { d: fmtDate(ok) })));
      if (net.length) lines.push(h('details', { class: 'sub' }, h('summary', null, t('net.details')), h('pre', null, net.map((x) => x.raw).join('\n'))));
    }
    for (const n of notes) if (NOTE_TEXT[n.kind]) lines.push(h('div', null, '⚠ ' + t(NOTE_TEXT[n.kind])));
    if (rate) lines.push(h('div', null, '⚠ ' + t('net.rate')));
    bar.hidden = lines.length === 0;
    if (!lines.length) { clear(bar); return; }
    const actions = [];
    if (net.length || browserOff) actions.push(h('button', { class: 'btn small', disabled: S.refreshing, onclick: () => refresh(false) }, t('net.retry')));
    if (rate || notes.some((x) => x.kind === 'searchRate')) actions.push(h('button', { class: 'btn small', onclick: () => setTab('settings') }, t('btn.settings')));
    bar.className = 'notice offline' + (net.length || browserOff ? ' bad' : '');
    fill(bar, h('div', { class: 'grow' }, lines), actions.length ? h('div', { class: 'acts' }, actions) : null);
  }

  async function loadInstalled() {
    S.installed = arr((await call('installed', {})).mods);
    renderTabs();
    if (S.tab === 'installed') renderInstalled();
    if (S.tab === 'profiles') renderProfiles();
    if (S.tab === 'order') loadOrder();
  }

  async function loadConfig() {
    S.config = await call('config', {});
    if (S.config.language) lang = S.config.language;
    renderBanner();
    renderFooter();
  }

  async function refresh(quiet) {
    if (S.refreshing) return;
    S.refreshing = true;
    S.refreshError = null;
    renderTabs();
    renderOffline();
    try {
      const r = await startJob('refresh', {});
      await waitJob(r.job);
    } catch (e) {
      S.refreshError = e;
      if (!quiet && e.code !== 'NET') toast('err', errText(e));
    }
    S.refreshing = false;
    await loadConfig();
    S.allTags = [];
    const all = arr((await call('catalog', {})).mods);
    if (all.length) S.full = all;
    const seen = new Map();
    for (const m of all) for (const tg of arr(m.tags)) seen.set(tg, (seen.get(tg) || 0) + 1);
    S.allTags = [...seen.entries()].sort((a, b) => b[1] - a[1]).map(([k]) => k);
    await loadCatalog();
    await loadInstalled();
    if (!S.refreshError && !netProblems().length) lastOk(true);
    renderOffline();
    renderFooter();
  }

  // ───────────────────────── подробности ─────────────────────────
  function closeDrawer() { S.selected = null; $('drawer').hidden = true; }

  async function openDrawer(m) {
    S.selected = m;
    renderDrawer();
    if (S.details[m.repo]) return;
    try {
      const r = await startJob('details', { repo: m.repo });
      S.details[m.repo] = r.cached ? r.cached : await waitJob(r.job);
    } catch (e) {
      S.details[m.repo] = { error: errText(e) };
    }
    if (S.selected && S.selected.repo === m.repo) renderDrawer();
  }

  function kv(rows) {
    const dl = h('dl', { class: 'kv' });
    for (const [k, v] of rows) { if (v == null || v === '') continue; dl.append(h('dt', null, k), h('dd', null, v)); }
    return dl;
  }

  function renderDrawer() {
    const m = S.selected;
    const d = $('drawer');
    if (!m) { d.hidden = true; return; }
    d.hidden = false;
    const det = S.details[m.repo];
    const link = 'https://github.com/' + m.repo;
    const ver = m.versions && m.versions[0];
    const body = h('div', { class: 'd-body' });
    body.append(h('div', { class: 'callout ' + (m.trust === 'verified' ? 'ok' : 'warn') }, t('trust.' + m.trust + '.long')));
    body.append(kv([
      [t('d.repo'), h('span', { class: 'copy', title: t('copy'), onclick: () => copy(link) }, m.repo)],
      [t('d.author'), m.author],
      [t('d.stars'), '★ ' + fmtStars(m.stars)],
      [t('d.updated'), fmtDate(m.updated)],
      [t('d.tags'), arr(m.tags).map((x) => '#' + x).join('  ')],
      [t('d.requires'), arr(m.requires).map((id) => id + ' (' + t(S.installed.some((x) => x.id === id) ? 'd.requires.ok' : 'd.requires.no') + ')').join(', ')],
      [t('d.version'), ver ? ver.version + (ver.size ? ' · ' + fmtBytes(ver.size) : '') : (m.latest || '')],
      [t('d.sha'), ver && ver.sha256 ? h('span', { class: 'copy', title: ver.sha256, onclick: () => copy(ver.sha256) }, ver.sha256.slice(0, 16) + '…') : ''],
      [t('d.compat'), m.compat && !m.compat.ok ? compatText(m.compat.reason) : ''],
    ]));
    body.append(h('h3', null, t('d.readme')));
    if (!det) body.append(h('div', { class: 'loading' }, h('span', { class: 'spinner' }), t('loading')));
    else if (det.error) body.append(h('div', { class: 'callout bad' }, det.error));
    else {
      const md = h('div', { class: 'md' });
      if (det.readme) md.append(window.renderMarkdown(det.readme, { onLink: copy, rawBase: 'https://raw.githubusercontent.com/' + m.repo + '/HEAD/' }));
      else md.append(h('p', { class: 'tag' }, det.readmeError || t('no.readme')));
      body.append(md);
      const rels = arr(det.releases);
      if (rels.length) {
        body.append(h('h3', null, t('d.releases')));
        for (const r of rels.slice(0, 5)) {
          body.append(h('div', { class: 'rel' }, h('b', null, r.name || r.tag), h('small', null, [r.tag, fmtDate(r.published), r.prerelease ? t('prerelease') : ''].filter(Boolean).join(' · ')),
            r.body ? h('pre', null, r.body) : null));
        }
      }
    }
    fill(d,
      h('div', { class: 'd-head' },
        h('div', { style: 'flex:1' }, h('h2', null, m.name), h('div', { class: 'meta' }, trustBadge(m.trust), m.author ? t('by', { a: m.author }) : '')),
        modAction(m),
        h('button', { class: 'btn ghost small', onclick: closeDrawer }, '✕')),
      body);
  }

  // ───────────────────────── окна ─────────────────────────
  function showModal(node) { const l = $('modal-layer'); fill(l, node); l.hidden = false; }
  function hideModal() { $('modal-layer').hidden = true; clear($('modal-layer')); }
  function modal(title, subtitle, body, buttons) {
    return h('div', { class: 'modal' }, h('header', null, h('h2', null, title), subtitle ? h('p', null, subtitle) : null),
      h('div', { class: 'm-body' }, body), h('footer', null, buttons));
  }

  const FLAG_INFO = {
    rules:    ['warn', 'perm.rules'],
    pascal:   ['warn', 'perm.pascal'],
    files:    ['bad',  'perm.files'],
    internet: ['warn', 'perm.internet'],
    network:  ['ok',   'perm.network'],
    profile:  ['warn', 'perm.profile'],
    world:    ['warn', 'perm.world'],
    patches:  ['warn', 'perm.patches'],
  };

  function permissions(rep) {
    const rows = [];
    const sides = arr(rep.sides);
    if (sides.includes('client') && !sides.includes('server') && !sides.includes('shared')) rows.push(['ok', t('perm.clientOnly'), t('perm.clientOnly.d')]);
    if (rep.assets) rows.push(['warn', t('perm.assets'), t('perm.assets.d')]);
    if (rep.content) rows.push(['warn', t('perm.content'), t('perm.content.d')]);
    if (rep.web) rows.push(['ok', t('perm.web'), t('perm.web.d')]);
    for (const f of arr(rep.flags)) {
      const info = FLAG_INFO[f];
      if (info) rows.push([info[0], t(info[1]), t(info[1] + '.d')]);
    }
    if (rep.multiplayer === 'required' && (sides.includes('server') || sides.includes('shared'))) rows.push(['warn', t('perm.mp'), t('perm.mp.d')]);
    return rows.length ? rows : [['ok', t('perm.none'), t('perm.none.d')]];
  }

  // Установка: prepare (скачать, проверить, распаковать в карантин) -> экран прав -> commit.
  async function install(spec) {
    if (S.busy) return false;
    S.busy = true;
    try { return await installFlow(spec); } finally { S.busy = false; hideModal(); }
  }

  function progressView(title, getCancel) {
    const bar = h('i'), stage = h('div', { class: 'stage' }, t('stage.resolve'));
    const cancel = h('button', { class: 'btn', onclick: () => getCancel && getCancel() }, t('btn.cancel'));
    showModal(modal(title, null, [h('div', { class: 'progress' }, bar), stage], [cancel]));
    return (s) => { bar.style.width = Math.round((s.progress || 0) * 100) + '%'; stage.textContent = t('stage.' + (s.stage || 'resolve')); };
  }

  async function installFlow(spec) {
    const label = spec.id || spec.repo || '';
    let jobId = null;
    const tick = progressView(t('install.preparing', { name: label }), () => jobId && call('cancel', { id: jobId }));
    let result;
    try {
      const started = await startJob('prepare', spec);
      jobId = started.job;
      result = await waitJob(jobId, tick);
    } catch (e) {
      if (e.code === 'CANCELLED') return false;
      if ((await errorModal(t('install.failed'), e, RETRIABLE.includes(e.code))) === 'retry') return installFlow(spec);
      return false;
    }
    const rep = result.report;
    const token = result.token;

    // нехватка зависимостей: сначала ставим их, потом возвращаемся
    const missing = arr(rep.missingRequires);
    if (missing.length) {
      const go = await confirmModal(t('deps.title'), t('deps.text', { name: rep.name }),
        h('div', { class: 'deps' }, missing.map((x) => h('span', { class: 'badge manual' }, x))), t('deps.install'), t('btn.cancel'));
      await call('discard', { token });
      if (!go) return false;
      for (const dep of missing) {
        const known = S.mods.find((x) => x.id === dep);
        const ok = await installFlow({ id: dep, repo: known ? known.repo : undefined });
        if (!ok) return false;
      }
      return installFlow(spec);
    }

    const incompatible = rep.compat && rep.compat.ok === false;
    const rows = permissions(rep).map(([kind, title, desc]) => h('div', { class: 'perm ' + kind }, h('i', { class: 'dot' }), h('div', null, h('b', null, title), h('span', null, desc))));
    const warnings = arr(rep.warnings).map((w) => h('div', { class: 'callout warn' }, '⚠ ' + t('warn.' + warnKey(w), { w })));
    const body = [
      h('div', { class: 'callout ' + (rep.trust === 'verified' ? 'ok' : 'warn') }, t('trust.' + rep.trust + '.long')),
      incompatible ? h('div', { class: 'callout bad' }, t('err.INCOMPATIBLE') + ' — ' + compatText(rep.compat.reason)) : null,
      rep.existing ? h('div', { class: 'callout warn' }, rep.existingManaged ? t('review.replace', { v: rep.existingVersion || '?' }) : t('review.conflict')) : null,
      h('div', { class: 'perm-list' }, rows),
      warnings,
      kv([[t('d.repo'), rep.repo], [t('d.version'), rep.version + (rep.tag ? ' (' + rep.tag + ')' : '')], [t('d.size'), fmtBytes(rep.downloadSize) + ' → ' + fmtBytes(rep.size) + ', ' + rep.files + ' ' + t('files')],
          [t('d.sha'), h('span', { class: 'copy', title: rep.sha256, onclick: () => copy(rep.sha256) }, String(rep.sha256).slice(0, 20) + '…')]]),
    ];
    const subtitle = (rep.author ? t('by', { a: rep.author }) + ' · ' : '') + rep.id;
    const accept = await choiceModal(t('review.title', { name: rep.name }), subtitle, body,
      incompatible ? null : t('btn.install'), t('btn.cancel'));
    if (!accept) { await call('discard', { token }); return false; }

    // commit
    let cjob = null;
    const ctick = progressView(t('install.installing', { name: rep.name }), null);
    try {
      const c = await startJob('commit', { token, force: !!(rep.existing && !rep.existingManaged && S.forceConflict) });
      cjob = c.job;
      const done = await waitJob(cjob, ctick);
      toast('ok', t('install.done', { name: rep.name, v: rep.version }) + (done.needsRestart ? ' ' + t('install.restart') : ''), 6500);
    } catch (e) {
      if (e.code === 'CONFLICT') {
        const force = await confirmModal(t('conflict.title'), t('conflict.text', { id: rep.id }), null, t('conflict.replace'), t('btn.cancel'));
        if (force) {
          const again = await prepareForced(spec);
          return again;
        }
      } else if ((await errorModal(t('install.failed'), e, RETRIABLE.includes(e.code))) === 'retry') {
        return installFlow(spec);
      }
      return false;
    }
    await loadConfig();
    await loadCatalog();
    await loadInstalled();
    return true;
  }

  // Конфликт с чужой папкой: подтверждено пользователем — повторяем с force.
  async function prepareForced(spec) {
    S.forceConflict = true;
    try { return await installFlow(spec); } finally { S.forceConflict = false; }
  }

  function warnKey(w) {
    if (w.indexOf('default branch') >= 0) return 'branch';
    if (w.indexOf('source archive') >= 0) return 'zipball';
    if (w.indexOf('not reviewed') >= 0) return 'manual';
    if (w.indexOf('game script') >= 0) return 'pascal';
    if (w.indexOf('no id') >= 0) return 'noid';
    if (w.indexOf('files') >= 0) return 'files';
    if (w.indexOf('internet') >= 0) return 'internet';
    return 'other';
  }

  // Окно ошибки: понятная фраза, что делать, и технические подробности отдельно (их можно скопировать).
  // err — ошибка моста {code, message}; при retry=true для сетевых сбоев есть кнопка «Повторить» (ответ 'retry').
  function errorModal(title, err, retry) {
    return new Promise((resolve) => {
      const e = err && typeof err === 'object' ? err : { code: 'GENERIC', message: String(err || '') };
      const hint = errHint(e);
      const detail = [e.code, e.message].filter(Boolean).join(': ');
      const body = [
        h('div', { class: 'callout bad' }, errBase(e)),
        hint ? h('p', { class: 'hint' }, hint) : null,
        detail ? h('details', { class: 'err-detail', open: true }, h('summary', null, t('err.details')), h('pre', null, detail),
          h('div', null, h('span', { class: 'copy', onclick: () => copy(detail) }, t('err.copy')))) : null,
      ];
      const buttons = retry
        ? [h('button', { class: 'btn', onclick: () => resolve(true) }, t('btn.close')), h('button', { class: 'btn primary', onclick: () => resolve('retry') }, t('net.retry'))]
        : [h('button', { class: 'btn primary', onclick: () => resolve(true) }, t('btn.ok'))];
      showModal(modal(title, null, body, buttons));
    });
  }

  function confirmModal(title, text, extra, yes, no) {
    return choiceModal(title, null, [h('p', null, text), extra], yes, no);
  }

  function choiceModal(title, subtitle, body, yes, no) {
    return new Promise((resolve) => {
      const buttons = [h('button', { class: 'btn', onclick: () => resolve(false) }, no)];
      if (yes) buttons.push(h('button', { class: 'btn primary', onclick: () => resolve(true) }, yes));
      showModal(modal(title, subtitle, body, buttons));
    });
  }

  // ───────────────────────── установленные ─────────────────────────
  // Конфликты и проблемы среди установленного (без обращения к сети): сломанный манифест, двойной id,
  // нет нужного мода или он выключен (зависимости берём из каталога), мод не подходит к этой версии.
  function computeProblems() {
    const out = [];
    const byId = new Map();
    for (const m of S.installed) {
      if (m.error) { out.push({ kind: 'broken', mod: m, text: t('prob.broken', { name: m.name || m.id, e: m.error }) }); continue; }
      if (!byId.has(m.id)) byId.set(m.id, []);
      byId.get(m.id).push(m);
    }
    for (const [id, list] of byId) {
      if (list.length > 1) out.push({ kind: 'dup', mod: list[0], text: t('prob.dup', { id, where: list.map((x) => (x.builtin ? 'builtin/' : 'mods/') + x.folder).join(', ') }) });
    }
    const cat = new Map();
    for (const e of arr(S.full || S.all)) cat.set(e.id, e);
    for (const m of S.installed) {
      if (m.error || m.builtin || !m.enabled) continue;
      const e = cat.get(m.id);
      if (!e) continue;
      for (const dep of arr(e.requires)) {
        const have = byId.get(dep);
        if (!have) out.push({ kind: 'missing', mod: m, dep, known: cat.get(dep), text: t('prob.missing', { name: m.name, dep }) });
        else if (!have.some((x) => x.enabled)) out.push({ kind: 'depOff', mod: m, dep, depMod: have[0], text: t('prob.depOff', { name: m.name, dep }) });
      }
      if (e.compat && e.compat.ok === false) out.push({ kind: 'incompat', mod: m, text: t('prob.incompat', { name: m.name }) });
    }
    return out;
  }

  function renderProblems() {
    const box = $('problems');
    const list = computeProblems();
    const real = S.installed.some((m) => !m.builtin);
    box.hidden = !list.length && !real;
    if (box.hidden) { clear(box); return; }
    if (!list.length) { box.className = 'problems ok'; fill(box, h('span', { class: 'dot' }), t('prob.none')); return; }
    box.className = 'problems';
    fill(box, h('h3', null, t('prob.title', { n: list.length })), list.map((p) => {
      const acts = [];
      if (p.kind === 'missing' && p.known) acts.push(h('button', { class: 'btn small primary', onclick: () => install({ id: p.dep, repo: p.known.repo }) }, t('prob.installDep', { dep: p.dep })));
      if (p.kind === 'depOff') acts.push(h('button', { class: 'btn small primary', onclick: () => toggle(p.depMod, true) }, t('prob.enableDep', { dep: p.dep })));
      return h('div', { class: 'prob ' + (p.kind === 'broken' || p.kind === 'dup' ? 'bad' : 'warn') }, h('i', { class: 'dot' }), h('span', { class: 'grow' }, p.text), acts);
    }));
  }

  function installedMatches(m, tokens, kind, problemIds) {
    if (kind === 'enabled' && !m.enabled) return false;
    if (kind === 'disabled' && m.enabled) return false;
    if (kind === 'updates' && !(m.updateAvailable && !m.pinned)) return false;
    if (kind === 'problems' && !problemIds.has(m.id)) return false;
    const hay = norm([m.name, m.id, m.description, m.author, m.repo, m.folder].join(' '));
    return tokens.every((tk) => hay.indexOf(tk) >= 0);
  }

  function renderInstalled() {
    const list = $('installed');
    const all = S.installed;
    const problems = computeProblems();
    const problemIds = new Set(problems.map((p) => p.mod.id));
    const tokens = norm(S.inst.query).split(/\s+/).filter(Boolean);
    const mods = all.filter((m) => installedMatches(m, tokens, S.inst.kind, problemIds));
    const updatable = all.filter((m) => m.updateAvailable && !m.pinned);
    $('inst-q').placeholder = t('inst.search');
    fill($('inst-chips'), [['', t('filter.all')], ['enabled', t('inst.f.enabled')], ['disabled', t('inst.f.disabled')], ['updates', t('inst.f.updates')], ['problems', t('inst.f.problems')]].map(([k, label]) => h('button', {
      class: 'chip' + (S.inst.kind === k ? ' on' : ''), onclick: () => { S.inst.kind = k; renderInstalled(); },
    }, label)));
    renderProblems();
    $('installed-empty').hidden = mods.length > 0;
    if (!all.length) fill($('installed-empty'), h('b', null, t('inst.empty')), t('inst.empty.hint'));
    else if (!mods.length) fill($('installed-empty'), h('b', null, t('inst.nomatch')), t('empty.nomatch.hint'),
      h('div', null, h('button', { class: 'btn', onclick: () => { S.inst = { query: '', kind: '' }; $('inst-q').value = ''; renderInstalled(); } }, t('btn.reset'))));
    const head = updatable.length ? h('div', { class: 'toolbar' }, h('button', { class: 'btn primary', onclick: updateAll }, t('inst.updateAll', { n: updatable.length }))) : null;
    fill(list, head, mods.map((m) => installedRow(m, problemIds.has(m.id))));
  }

  function installedRow(m, hasProblem) {
    const acts = [];
    if (!m.builtin) {
      if (m.updateAvailable) acts.push(h('button', { class: 'btn primary small', onclick: () => install({ id: m.id, repo: m.repo }) }, t('btn.update', { v: m.latest })));
      if (m.hasBackup) acts.push(h('button', { class: 'btn small', title: t('btn.rollback.tip'), onclick: () => rollback(m) }, t('btn.rollback')));
      if (m.source !== 'local' && m.source !== 'builtin') acts.push(h('button', { class: 'btn small ghost', onclick: () => pin(m) }, m.pinned ? t('btn.unpin') : t('btn.pin')));
      acts.push(h('button', { class: 'btn small danger', onclick: () => remove(m) }, t('btn.remove')));
    }
    const sw = h('label', { class: 'switch', title: m.builtin ? t('inst.builtin.tip') : t('inst.toggle') },
      h('input', { type: 'checkbox', checked: m.enabled, disabled: m.builtin, onchange: (e) => toggle(m, e.target.checked) }), h('span'));
    return h('div', { class: 'row' + (m.enabled ? '' : ' off') }, sw,
      h('div', { class: 'info' },
        h('div', { class: 'name' }, h('b', null, m.name || m.id), h('small', null, 'v' + (m.version || '?')),
          h('span', { class: 'badge ' + (m.builtin ? 'builtin' : m.source) }, m.builtin ? t('inst.builtin') : t('trust.' + (m.source === 'local' ? 'local' : m.source))),
          m.enabled ? null : h('span', { class: 'badge manual' }, t('inst.off')),
          hasProblem ? h('span', { class: 'badge bad' }, '⚠ ' + t('inst.hasProblem')) : null,
          m.pinned ? h('span', { class: 'badge warn' }, '📌 ' + t('pinned')) : null,
          m.updateAvailable ? h('span', { class: 'badge update' }, '↑ ' + m.latest) : null,
          m.error ? h('span', { class: 'badge bad' }, t('inst.error')) : null),
        h('div', { class: 'sub' }, m.error || m.description || m.repo || m.folder)),
      h('div', { class: 'acts' }, acts));
  }

  async function toggle(m, on) {
    const r = await call('setEnabled', { id: m.id, enabled: on });
    if (r.error) toast('err', errText(r.error));
    await loadInstalled();
  }
  async function pin(m) { await call('pin', { id: m.id, pinned: !m.pinned }); await loadInstalled(); }
  async function rollback(m) {
    const yes = await confirmModal(t('rollback.title'), t('rollback.text', { name: m.name }), null, t('btn.rollback'), t('btn.cancel'));
    hideModal();
    if (!yes) return;
    const r = await call('rollback', { id: m.id });
    if (r.error) toast('err', errText(r.error)); else toast('ok', t('rollback.done', { name: m.name, v: r.version }));
    await loadConfig(); await loadCatalog(); await loadInstalled();
  }
  async function remove(m) {
    const yes = await confirmModal(t('remove.title'), t('remove.text', { name: m.name }), null, t('btn.remove'), t('btn.cancel'));
    hideModal();
    if (!yes) return;
    const r = await call('remove', { id: m.id });
    if (r.error) toast('err', errText(r.error)); else toast('ok', t('remove.done', { name: m.name }));
    await loadConfig(); await loadCatalog(); await loadInstalled();
  }
  async function updateAll() {
    for (const m of S.installed.filter((x) => x.updateAvailable && !x.pinned)) {
      const ok = await install({ id: m.id, repo: m.repo });
      if (!ok) break;
    }
  }

  // ───────────────────────── профили ─────────────────────────
  // Профиль = именованный набор включённых модов (и их порядок загрузки). Хранится в C++ (modloader/hub.profiles.json),
  // переключается одним вызовом hub.profileApply; экспорт и импорт — текст JSON и файл в modloader/hub/profiles.
  const enabledIds = () => new Set(S.installed.filter((m) => !m.builtin && !m.error && m.enabled).map((m) => m.id));

  function profileChanged(p) {
    const now = enabledIds();
    const had = new Set(arr(p.mods));
    if (now.size !== had.size) return true;
    for (const id of now) if (!had.has(id)) return true;
    return false;
  }

  async function loadProfiles() {
    const r = await call('profiles', {});
    if (r.error) { toast('err', errText(r.error)); return; }
    S.profiles = arr(r.profiles);
    S.activeProfile = r.active || '';
    const f = await call('profileFiles', {});
    S.profileFiles = arr(f.files);
    renderTabs();
    if (S.tab === 'profiles') renderProfiles();
  }

  function infoModal(title, body) {
    return new Promise((resolve) => showModal(modal(title, null, body, [h('button', { class: 'btn primary', onclick: () => resolve(true) }, t('btn.ok'))])));
  }

  function promptModal(title, initial, placeholder, yes) {
    return new Promise((resolve) => {
      const input = h('input', { type: 'text', value: initial || '', placeholder, maxlength: '40', spellcheck: 'false' });
      wireKeyboard(input);
      input.addEventListener('keydown', (e) => { if (e.key === 'Enter') resolve(input.value); });
      showModal(modal(title, null, input, [h('button', { class: 'btn', onclick: () => resolve(null) }, t('btn.cancel')),
                                            h('button', { class: 'btn primary', onclick: () => resolve(input.value) }, yes)]));
      setTimeout(() => { try { input.focus(); } catch (e) { /* не важно */ } }, 0);
    });
  }

  async function profileSave(name) {
    const r = await call('profileSave', { name });
    if (r.error) { toast('err', errText(r.error)); return false; }
    S.activeProfile = r.active || r.name;
    S.profName = '';
    toast('ok', t('prof.saved', { name: r.name }));
    await loadProfiles();
    return true;
  }

  async function profileApply(p) {
    if (S.busy) return;
    S.busy = true;
    try {
      const r = await call('profileApply', { name: p.name });
      if (r.error) { await errorModal(t('prof.apply.title', { name: p.name }), r.error); return; }
      await loadConfig(); await loadInstalled(); await loadProfiles(); await loadCatalog();
      toast('ok', t('prof.applied', { name: p.name }));
      const missing = arr(r.missing), warns = arr(r.warnings);
      if (missing.length || warns.length || r.needsRestart) {
        const none = t('prof.apply.none');
        await infoModal(t('prof.apply.title', { name: p.name }), [
          h('p', null, t('prof.apply.summary', { on: arr(r.enabled).join(', ') || none, off: arr(r.disabled).join(', ') || none })),
          missing.length ? h('div', { class: 'callout warn' }, t('prof.apply.missing') + ' ' + missing.join(', ')) : null,
          warns.map((w) => h('div', { class: 'callout warn' }, t('prof.apply.warn', { id: w.id, dep: w.requires }))),
          r.needsRestart ? h('div', { class: 'callout warn' }, t('prof.apply.restart')) : null,
        ]);
        hideModal();
      }
    } finally { S.busy = false; }
  }

  async function profileExport(p) {
    const r = await call('profileExport', { name: p.name });
    if (r.error) { toast('err', errText(r.error)); return; }
    await infoModal(t('prof.export.title', { name: p.name }), [
      h('p', null, t('prof.export.saved')), h('pre', { class: 'code' }, r.file),
      h('p', null, t('prof.export.text'), ' ', h('span', { class: 'copy', onclick: () => copy(r.text) }, t('prof.export.copy'))),
      h('pre', { class: 'code' }, r.text),
    ]);
    hideModal();
  }

  async function profileRename(p) {
    const name = await promptModal(t('prof.rename.title'), p.name, t('prof.rename.ph'), t('prof.rename'));
    hideModal();
    if (name == null || !name.trim() || name === p.name) return;
    const r = await call('profileRename', { name: p.name, newName: name });
    if (r.error) { toast('err', errText(r.error)); return; }
    toast('ok', t('prof.renamed', { name }));
    await loadProfiles();
  }

  async function profileDelete(p) {
    const yes = await confirmModal(t('prof.delete.title'), t('prof.delete.text', { name: p.name }), null, t('prof.delete'), t('btn.cancel'));
    hideModal();
    if (!yes) return;
    const r = await call('profileDelete', { name: p.name });
    if (r.error) { toast('err', errText(r.error)); return; }
    toast('ok', t('prof.deleted', { name: p.name }));
    await loadProfiles();
  }

  async function profileImport(args) {
    const r = await call('profileImport', args);
    if (r.error) { toast('err', errText(r.error)); return; }
    S.importText = '';
    toast('ok', t('prof.imported', { name: r.name }) + (arr(r.missing).length ? t('prof.imported.missing', { n: arr(r.missing).length }) : '') +
      (r.skipped ? t('prof.imported.skipped', { n: r.skipped }) : ''), 6500);
    await loadProfiles();
  }

  function profileRow(p) {
    const active = p.name === S.activeProfile;
    const changed = active && profileChanged(p);
    return h('div', { class: 'row' + (active ? ' active' : '') },
      h('div', { class: 'info' },
        h('div', { class: 'name' }, h('b', null, p.name), h('small', null, t('prof.mods', { n: p.count })),
          active ? h('span', { class: 'badge verified' }, t('prof.active')) : null,
          changed ? h('span', { class: 'badge warn' }, t('prof.modified')) : null,
          arr(p.missing).length ? h('span', { class: 'badge bad', title: arr(p.missing).join(', ') }, t('prof.missing', { n: p.missing.length })) : null),
        h('div', { class: 'sub' }, arr(p.mods).join(', ') || '—')),
      h('div', { class: 'acts' },
        h('button', { class: 'btn primary small', disabled: active && !changed, onclick: () => profileApply(p) }, t('prof.switch')),
        h('button', { class: 'btn small', title: t('prof.update.tip'), onclick: () => profileSave(p.name) }, t('prof.update')),
        h('button', { class: 'btn small ghost', onclick: () => profileRename(p) }, t('prof.rename')),
        h('button', { class: 'btn small ghost', onclick: () => profileExport(p) }, t('prof.export')),
        h('button', { class: 'btn small danger', onclick: () => profileDelete(p) }, t('prof.delete'))));
  }

  function renderProfiles() {
    const nameIn = h('input', { type: 'text', value: S.profName, placeholder: t('prof.name.ph'), maxlength: '40', spellcheck: 'false' });
    nameIn.addEventListener('input', (e) => { S.profName = e.target.value; });
    nameIn.addEventListener('keydown', (e) => { if (e.key === 'Enter') profileSave(nameIn.value); });
    const text = h('textarea', { rows: '4', placeholder: t('prof.import.ph'), spellcheck: 'false' });
    text.value = S.importText;
    text.addEventListener('input', (e) => { S.importText = e.target.value; });
    const fileSel = h('select', null, h('option', { value: '' }, t('prof.import.none')), S.profileFiles.map((f) => h('option', { value: f }, f)));
    wireKeyboard(nameIn, text);
    fill($('profiles'),
      h('div', { class: 'group' }, h('h3', null, t('prof.title')), h('div', { class: 'hint' }, t('prof.intro')),
        h('div', { class: 'line' }, nameIn, h('button', { class: 'btn primary', onclick: () => profileSave(nameIn.value) }, t('prof.save')))),
      S.profiles.length ? h('div', { class: 'list' }, S.profiles.map(profileRow))
                        : h('div', { class: 'empty' }, h('b', null, t('prof.empty')), t('prof.empty.hint')),
      h('div', { class: 'group' }, h('h3', null, t('prof.import')), h('div', { class: 'hint' }, t('prof.import.hint')), text,
        h('div', { class: 'line' }, S.profileFiles.length ? [h('label', null, t('prof.import.file')), fileSel] : null,
          h('button', { class: 'btn', onclick: () => {
            if (fileSel.value) profileImport({ file: fileSel.value });
            else if (text.value.trim()) profileImport({ text: text.value });
          } }, t('prof.import.btn')))));
  }

  // ───────────────────────── порядок загрузки ─────────────────────────
  // Показ порядка берётся у C++ (hub.order): он повторяет то, как LuaHost сортирует моды. Менять порядок можно у модов
  // из mods/ — игрок задаёт очерёдность, C++ записывает её в modorder.txt (priority 10, 20, 30…), зависимости всё равно
  // грузятся раньше зависящих.
  async function loadOrder() {
    const r = await call('order', {});
    if (r.error) { toast('err', errText(r.error)); return; }
    S.order = { mods: arr(r.mods), hasOverrides: !!r.hasOverrides };
    if (S.tab === 'order') renderOrder();
  }

  const movable = (m) => !m.builtin && m.loaded && !m.error;

  async function moveMod(id, dir) {
    const ids = S.order.mods.filter(movable).map((m) => m.id);
    const i = ids.indexOf(id), j = i + dir;
    if (i < 0 || j < 0 || j >= ids.length) return;
    [ids[i], ids[j]] = [ids[j], ids[i]];
    const r = await call('setOrder', { ids });
    if (r.error) { toast('err', errText(r.error)); return; }
    S.order = { mods: arr(r.order && r.order.mods), hasOverrides: !!(r.order && r.order.hasOverrides) };
    const got = S.order.mods.filter(movable).map((m) => m.id);
    const asked = ids.join(',') === got.join(',');
    toast(asked ? 'ok' : 'err', t(asked ? 'order.changed' : 'order.adjusted') + (r.needsRestart ? ' ' + t('order.restart') : ''), asked ? 3500 : 6500);
    await loadConfig();
    renderOrder();
  }

  async function resetOrder() {
    const r = await call('resetOrder', {});
    if (r.error) { toast('err', errText(r.error)); return; }
    S.order = { mods: arr(r.order && r.order.mods), hasOverrides: !!(r.order && r.order.hasOverrides) };
    toast('ok', t('order.reset.done') + (r.needsRestart ? ' ' + t('order.restart') : ''));
    await loadConfig();
    renderOrder();
  }

  function orderRow(m) {
    const ids = S.order.mods.filter(movable).map((x) => x.id);
    const pos = ids.indexOf(m.id);
    const arrows = movable(m) ? [
      h('button', { class: 'btn small ghost', title: t('order.up'), disabled: pos <= 0, onclick: () => moveMod(m.id, -1) }, '▲'),
      h('button', { class: 'btn small ghost', title: t('order.down'), disabled: pos < 0 || pos >= ids.length - 1, onclick: () => moveMod(m.id, 1) }, '▼'),
    ] : null;
    return h('div', { class: 'row' + (m.loaded ? '' : ' off') },
      h('div', { class: 'order-no' }, m.loaded ? String(m.index + 1) : '–'),
      h('div', { class: 'info' },
        h('div', { class: 'name' }, h('b', null, m.name || m.id), h('small', null, 'v' + (m.version || '?')),
          m.builtin ? h('span', { class: 'badge builtin', title: t('order.fixed.tip') }, t('order.builtin')) : null,
          m.enabled ? null : h('span', { class: 'badge manual' }, t('order.off')),
          m.error ? h('span', { class: 'badge bad', title: m.error }, t('inst.error')) : null,
          m.overridden ? h('span', { class: 'badge update' }, t('order.mine')) : null,
          h('span', { class: 'tag' }, t('order.priority', { n: m.priority }))),
        h('div', { class: 'sub' }, m.error || (arr(m.requires).length ? t('order.requires', { list: arr(m.requires).join(', ') }) : m.id))),
      h('div', { class: 'acts' }, arrows));
  }

  function renderOrder() {
    const mods = S.order.mods;
    const head = h('div', { class: 'group' }, h('h3', null, t('order.title')), h('div', { class: 'hint' }, t('order.intro')),
      h('div', { class: 'line' }, h('span', { class: 'badge ' + (S.order.hasOverrides ? 'update' : 'manual') }, t(S.order.hasOverrides ? 'order.custom' : 'order.default')),
        S.order.hasOverrides ? h('button', { class: 'btn small', onclick: resetOrder }, t('order.reset')) : null));
    fill($('order'), head, mods.length ? h('div', { class: 'list' }, mods.map(orderRow)) : h('div', { class: 'empty' }, h('b', null, t('order.empty'))));
  }

  // ───────────────────────── настройки ─────────────────────────
  function renderSettings() {
    const c = S.config || {};
    const index = h('input', { type: 'text', value: c.index || '', spellcheck: 'false' });
    const topic = h('input', { type: 'text', value: c.topic || '', spellcheck: 'false' });
    const token = h('input', { type: 'password', placeholder: c.hasToken ? t('set.token.saved') : 'ghp_…', autocomplete: 'off' });
    const langSel = h('select', null, [['', t('set.lang.auto')], ['ru', 'Русский'], ['uk', 'Українська'], ['en', 'English']].map(([v, l]) => h('option', { value: v }, l)));
    langSel.value = c.language || '';
    const save = h('button', { class: 'btn primary', onclick: async () => {
      const args = { index: index.value.trim(), topic: topic.value.trim(), language: langSel.value };
      if (token.value) args.token = token.value;
      const r = await call('setConfig', args);
      if (r.error) { toast('err', errText(r.error)); return; }
      token.value = '';
      lang = langSel.value || detectLang();
      toast('ok', t('set.saved'));
      await loadConfig();
      applyLang();
      refresh(true);
    } }, t('btn.save'));
    const clearTok = h('button', { class: 'btn danger', onclick: async () => { await call('setConfig', { token: '' }); toast('ok', t('set.token.cleared')); await loadConfig(); renderSettings(); } }, t('set.token.clear'));
    wireKeyboard(index, topic, token);
    fill($('settings'),
      h('div', { class: 'group' }, h('h3', null, t('set.source')),
        h('label', null, t('set.index')), index,
        c.indexIsPlaceholder ? h('div', { class: 'callout warn' }, t('notice.placeholder')) : null,
        h('div', { class: 'hint' }, t('set.index.hint')),
        h('label', null, t('set.topic')), topic, h('div', { class: 'hint' }, t('set.topic.hint'))),
      h('div', { class: 'group' }, h('h3', null, t('set.token')),
        h('div', { class: 'hint' }, t('set.token.hint')), h('div', { class: 'line' }, token, c.hasToken ? clearTok : null)),
      h('div', { class: 'group' }, h('h3', null, t('set.language')), langSel),
      h('div', null, save),
      h('div', { class: 'group' }, h('h3', null, t('set.about')),
        kv([['ModHub', c.modloaderVersion], [t('set.game'), c.gameVersion || '—'],
            [t('set.rate'), c.rateLimit && c.rateLimit.remaining != null ? String(c.rateLimit.remaining) : '—'],
            [t('set.note'), noteSummary(c.note)]])));
  }

  function noteSummary(note) {
    const parts = parseNote(note);
    if (!parts.length) return t('net.ok');
    const net = parts.some((x) => x.net);
    const text = [net ? t('net.offline.saved') : null].concat(parts.filter((x) => NOTE_TEXT[x.kind]).map((x) => t(NOTE_TEXT[x.kind]))).filter(Boolean).join(' ');
    return h('span', { title: parts.map((x) => x.raw).join('\n') }, text || parts.map((x) => x.raw).join('; '));
  }

  // ───────────────────────── клавиатура ─────────────────────────
  // Игра по умолчанию забирает клавиши: пока в поле ввода курсор, клавиатура — странице.
  function wireKeyboard(...inputs) {
    for (const i of inputs) {
      i.addEventListener('focus', () => { try { game.keyboard(true); } catch (e) {} });
      i.addEventListener('blur', () => { try { game.keyboard(false); } catch (e) {} });
    }
  }

  function detectLang() {
    const n = (navigator.language || 'en').toLowerCase();
    if (n.startsWith('ru')) return 'ru';
    if (n.startsWith('uk') || n.startsWith('ua')) return 'uk';
    return 'en';
  }

  function applyLang() {
    document.documentElement.lang = lang;
    renderTabs();
    renderToolbar();
    renderBanner();
    renderFooter();
    loadCatalog();
    if (S.tab === 'installed') renderInstalled();
    if (S.tab === 'profiles') renderProfiles();
    if (S.tab === 'order') renderOrder();
    if (S.tab === 'settings') renderSettings();
    renderDrawer();
  }

  // ───────────────────────── запуск ─────────────────────────
  function close() {
    try { game.keyboard(false); } catch (e) {}
    if (window.game && game.close) game.close();
  }

  async function waitForBridge() {
    const mock = /[?&]mock\b/.test(location.search);
    if (mock) {
      await new Promise((resolve, reject) => {
        const s = document.createElement('script');
        s.src = 'mock.js';
        s.onload = resolve;
        s.onerror = () => reject(new Error('mock.js'));
        document.head.append(s);
      });
    }
    for (let i = 0; i < 200; i++) {            // мост появляется после загрузки страницы
      if (window.game && game.api) return true;
      await sleep(50);
    }
    return false;
  }

  async function main() {
    lang = detectLang();
    $('btn-close').addEventListener('click', close);
    $('btn-refresh').addEventListener('click', () => refresh(false));
    $('btn-lang').addEventListener('click', async () => {
      lang = ({ ru: 'en', uk: 'en' })[lang] || 'ru'; // ru↔en; uk выбирается в настройках или по языку системы
      await call('setConfig', { language: lang });
      applyLang();
    });
    let debounce = 0;
    $('q').addEventListener('input', (e) => { clearTimeout(debounce); debounce = setTimeout(() => { S.filter.query = e.target.value; renderCatalog(); }, 120); });
    let idebounce = 0;
    $('inst-q').addEventListener('input', (e) => { clearTimeout(idebounce); idebounce = setTimeout(() => { S.inst.query = e.target.value; renderInstalled(); }, 120); });
    // Сеть вернулась — тихо обновляем каталог (без шума, если всё в порядке).
    window.addEventListener('online', () => { if (netProblems().length) refresh(true); else renderOffline(); });
    window.addEventListener('offline', renderOffline);
    $('sort').addEventListener('change', (e) => { S.filter.sort = e.target.value; loadCatalog(); });
    wireKeyboard($('q'), $('link'), $('inst-q'));
    $('btn-link').addEventListener('click', async () => {
      const text = $('link').value.trim();
      if (!text) return;
      const p = await call('parse', { text });
      if (p.error) { toast('err', errText(p.error)); return; }
      $('link').value = '';
      install({ repo: p.repo + (p.ref ? '@' + p.ref : '') });
    });
    $('link').addEventListener('keydown', (e) => { if (e.key === 'Enter') $('btn-link').click(); });
    document.addEventListener('keydown', (e) => {
      if (e.key !== 'Escape') return;
      if (!$('modal-layer').hidden) return;      // окно закрывается своей кнопкой
      if (!$('drawer').hidden) closeDrawer(); else close();
    });
    $('backdrop').addEventListener('click', close);

    if (!(await waitForBridge())) {
      fill($('grid'), h('div', { class: 'empty' }, h('b', null, t('err.nobridge.title')), t('err.nobridge.text')));
      return;
    }
    try { await loadConfig(); } catch (e) { toast('err', String(e.message || e)); }
    if (S.config.language) lang = S.config.language;
    await loadInstalled();      // сначала установленные: значки «установлен/обновить» нужны уже первой отрисовке каталога
    applyLang();
    setTab('catalog');
    await loadCatalog();
    refresh(true);

    // уведомления о завершённых в фоне задачах не нужны: страница ждёт каждую сама
  }

  main();
})();
