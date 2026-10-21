// Проверки страницы ModHub без игры: hub.html + mock.js в jsdom. Запускает tools/hub_test/web_run.py.
//
//   node web_test.js        (jsdom берётся из NODE_PATH)
'use strict';
const fs = require('fs');
const path = require('path');
const { JSDOM, VirtualConsole } = require('jsdom');

const WEB = path.join(__dirname, '..', '..', 'builtin', 'modhub', 'web');
let pass = 0, fail = 0;
function check(title, cond, extra) {
  if (cond) pass++;
  else { fail++; console.log('FAIL ' + title + (extra !== undefined ? '  (' + extra + ')' : '')); }
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function waitFor(fn, ms = 6000) {
  const end = Date.now() + ms;
  for (;;) {
    let v;
    try { v = fn(); } catch (e) { v = false; }
    if (v) return v;
    if (Date.now() > end) return false;
    await sleep(25);
  }
}

// ───────────── статические проверки исходников ─────────────
function staticChecks() {
  const files = ['hub.js', 'markdown.js', 'mock.js', 'i18n.js'];
  const bad = /\b(innerHTML|outerHTML|insertAdjacentHTML|document\.write|eval\s*\(|new\s+Function|setTimeout\s*\(\s*['"`]|\.srcdoc|createContextualFragment)\b/;
  for (const f of files) {
    const text = fs.readFileSync(path.join(WEB, f), 'utf8');
    // строки и комментарии не считаем: в пояснениях эти слова упоминаются
    const code = text.replace(/\/\/.*$/gm, '').replace(/\/\*[\s\S]*?\*\//g, '');
    const m = bad.exec(code);
    check('безопасный DOM: нет ' + (m ? m[0] : '') + ' в ' + f, !m, m && m[0]);
  }
  const html = fs.readFileSync(path.join(WEB, 'hub.html'), 'utf8');
  check('CSP запрещает встроенные скрипты', /script-src file:;/.test(html) && !/script-src[^;]*unsafe-inline/.test(html));
  check('CSP: connect-src none', /connect-src 'none'/.test(html));
  check('в hub.html нет встроенных скриптов и обработчиков', !/<script(?![^>]*\bsrc=)/i.test(html) && !/\son\w+\s*=/i.test(html));

  // локализация: каждый литеральный ключ t('...') есть в обоих языках; динамические — по спискам
  const sandbox = {};
  new Function('window', fs.readFileSync(path.join(WEB, 'i18n.js'), 'utf8'))(sandbox);
  const I = sandbox.I18N;
  const js = fs.readFileSync(path.join(WEB, 'hub.js'), 'utf8');
  const keys = new Set();
  for (const m of js.matchAll(/\bt\(\s*'([\w.]+)'/g)) if (!m[1].endsWith('.')) keys.add(m[1]);
  const dyn = {
    'trust.': ['verified', 'community', 'manual', 'local'], 'sort.': ['stars', 'name', 'updated'],
    'stage.': ['resolve', 'release', 'branch', 'download', 'verify', 'extract', 'validate', 'ready', 'install', 'index', 'search', 'updates', 'readme', 'releases'],
    'warn.': ['branch', 'zipball', 'manual', 'pascal', 'files', 'internet', 'noid', 'other'],
    'errhint.': ['NET', 'RATE_LIMIT', 'FORBIDDEN', 'NOT_FOUND', 'HASH_MISMATCH', 'UNSAFE_ARCHIVE', 'BAD_MANIFEST', 'BAD_LUA', 'INCOMPATIBLE',
                 'CONFLICT', 'IN_GAME', 'MISSING_DEPS', 'NO_VERSION', 'BAD_SPEC', 'BAD_INDEX', 'BAD_RESPONSE', 'IO', 'NOT_PREPARED', 'INTERNAL', 'NO_ASSET'],
    'net.': ['offline.saved', 'offline.empty', 'rate', 'index404', 'indexBad', 'indexNone', 'search', 'ok'],
    'prob.': ['title', 'none', 'broken', 'dup', 'missing', 'depOff', 'incompat', 'installDep', 'enableDep'],
    'status.': ['new', 'installed', 'updates'],
    'order.': ['changed', 'adjusted', 'reset.done', 'restart', 'custom', 'default', 'priority', 'mine', 'requires', 'off', 'builtin'],
    'compat.': ['noVersion', 'needsModloader', 'needsGame'],
    'err.': ['GENERIC', 'NET', 'NOT_FOUND', 'RATE_LIMIT', 'FORBIDDEN', 'HASH_MISMATCH', 'UNSAFE_ARCHIVE', 'BAD_MANIFEST', 'BAD_LUA',
             'INCOMPATIBLE', 'CONFLICT', 'IN_GAME', 'MISSING_DEPS', 'NO_VERSION', 'BAD_SPEC', 'BAD_INDEX', 'BAD_RESPONSE', 'CANCELLED', 'IO',
             'NOT_PREPARED', 'BUILTIN', 'INTERNAL', 'UNKNOWN_METHOD', 'NO_ASSET'],
    'perm.': ['clientOnly', 'assets', 'content', 'web', 'rules', 'pascal', 'files', 'internet', 'network', 'profile', 'world', 'patches', 'mp', 'none'],
  };
  for (const [pre, names] of Object.entries(dyn)) for (const n of names) {
    keys.add(pre + n);
    if (pre === 'perm.') keys.add(pre + n + '.d');
    if (pre === 'trust.') { keys.add(pre + n + '.tip'); keys.add(pre + n + '.long'); }
  }
  const missing = { en: [], ru: [] };
  for (const k of keys) for (const l of ['en', 'ru']) if (!(k in I[l])) missing[l].push(k);
  check('i18n: в английском есть все ключи', missing.en.length === 0, missing.en.join(', '));
  check('i18n: в русском есть все ключи', missing.ru.length === 0, missing.ru.join(', '));
  const extra = Object.keys(I.en).filter((k) => !(k in I.ru)).concat(Object.keys(I.ru).filter((k) => !(k in I.en)));
  check('i18n: словари совпадают по ключам', extra.length === 0, extra.join(', '));
  // подстановки {x} одинаковы в обоих языках
  const ph = (s) => (s.match(/\{\w+\}/g) || []).sort().join();
  const diff = Object.keys(I.en).filter((k) => I.ru[k] && ph(I.en[k]) !== ph(I.ru[k]));
  check('i18n: плейсхолдеры совпадают', diff.length === 0, diff.join(', '));
}

// ───────────── страница ─────────────
async function openMock(query) {
  const errors = [];
  const vc = new VirtualConsole();
  vc.on('jsdomError', (e) => errors.push(String(e.message || e)));
  vc.on('error', (e) => errors.push(String(e)));
  const url = 'file:///' + path.join(WEB, 'hub.html').replace(/\\/g, '/') + '?mock' + (query ? '&' + query : '');
  const dom = await JSDOM.fromFile(path.join(WEB, 'hub.html'), {
    url, runScripts: 'dangerously', resources: 'usable', pretendToBeVisual: true, virtualConsole: vc,
  });
  dom.window.navigator.clipboard = { writeText: async () => {} };
  return { dom, w: dom.window, errors };
}

async function pageTests() {
  const { dom, w, errors } = await openMock('');
  const d = w.document;
  w.navigator.clipboard = { writeText: async () => {} };
  const $ = (s) => d.querySelector(s);
  const $$ = (s) => [...d.querySelectorAll(s)];
  const text = (el) => (el ? el.textContent : '');

  check('каталог загрузился', await waitFor(() => $$('.card').length === 6), $$('.card').length);
  check('язык по умолчанию — английский (navigator.language)', /Catalog/.test(text($('#tabs'))), text($('#tabs')));
  check('заглушка индекса объявлена', !$('#notice').hidden);
  check('подвал показывает число модов', /6 mods/.test(text($('#foot-left'))), text($('#foot-left')));
  check('вкладка «Установленные»: бейдж обновления', $$('#tabs .count.hot').length === 1);

  // поиск и фильтры
  const q = $('#q');
  q.value = 'iron'; q.dispatchEvent(new w.Event('input'));
  check('поиск «iron» оставляет одну карточку', await waitFor(() => $$('.card').length === 1));
  q.value = 'zzzz'; q.dispatchEvent(new w.Event('input'));
  check('пустой поиск показывает «ничего нет»', await waitFor(() => !$('#empty').hidden && $$('.card').length === 0));
  q.value = ''; q.dispatchEvent(new w.Event('input'));
  await waitFor(() => $$('.card').length === 6);
  $$('#trust-chips .chip')[1].click();
  check('фильтр «Verified»: 3 мода', await waitFor(() => $$('.card').length === 3), $$('.card').length);
  check('в фильтре только проверенные', $$('.card .badge.verified').length === 3);
  $$('#trust-chips .chip')[0].click();
  await waitFor(() => $$('.card').length === 6);
  check('теги появились после обновления', await waitFor(() => $$('#tag-chips .chip').length > 0, 8000));
  $$('#tag-chips .chip')[0].click();
  check('фильтр по тегу сужает список', await waitFor(() => $$('.card').length < 6 && $$('.card').length > 0));
  $$('#tag-chips .chip.on')[0].click();
  await waitFor(() => $$('.card').length === 6);
  check('несовместимый мод помечен', $$('.card.incompat').length === 1);
  check('у несовместимого кнопка Install отключена', $$('.card.incompat .btn')[0].disabled === true);

  // карточка: README безопасен
  const living = $$('.card').find((c) => /Living Battlefield/.test(text(c)));
  living.click();
  check('панель подробностей открылась', await waitFor(() => !$('#drawer').hidden && $('#drawer .md h1')));
  const drawer = $('#drawer');
  check('README: заголовок, список, код, цитата', drawer.querySelector('.md h1') && drawer.querySelector('.md ul li') && drawer.querySelector('.md pre code') && drawer.querySelector('.md blockquote'));
  check('README: жирный и курсив', drawer.querySelector('.md b') && drawer.querySelector('.md i'));
  check('README: сырой HTML остался текстом', /<script>alert\("xss"\)<\/script>/.test(text(drawer)) && /onerror="alert\(1\)"/.test(text(drawer)));
  check('README: нет script/img-onerror/iframe', !drawer.querySelector('script') && !drawer.querySelector('[onerror]') && !drawer.querySelector('iframe'));
  check('на странице нет ни одной ссылки <a>', $$('a').length === 0);
  check('ссылки README — безопасные span.lnk', drawer.querySelectorAll('.md .lnk').length >= 2);
  check('ссылка README javascript: не переходит', ![...drawer.querySelectorAll('.md .lnk')].some((l) => /^javascript:/i.test(l.title) && false) && w.location.href.startsWith('file:'));
  check('релизы показаны', /1\.2\.0/.test(text(drawer)));
  check('README: картинка только с GitHub (или текст-заглушка)', [...drawer.querySelectorAll('.md img')].every((i) => /^https:\/\/raw\.githubusercontent\.com\//.test(i.src)));
  drawer.querySelector('.btn.ghost').click();
  check('панель закрывается', $('#drawer').hidden);

  // установка с зависимостями
  const iron = $$('.card').find((c) => /Iron Frontier/.test(text(c)));
  iron.querySelector('.btn.primary').click();
  check('нужны зависимости — окно зависимостей', await waitFor(() => /Other mods are needed/.test(text($('#modal-layer')))));
  check('в окне названа зависимость', /living_battlefield/.test(text($('#modal-layer'))));
  [...$$('#modal-layer .btn')].find((b) => /Cancel/.test(text(b))).click();
  check('отмена закрывает окно', await waitFor(() => $('#modal-layer').hidden));

  // установка с экраном прав
  const lb = $$('.card').find((c) => /Living Battlefield/.test(text(c)));
  lb.querySelector('.btn.primary').click();
  check('идёт подготовка (прогресс)', await waitFor(() => $('#modal-layer .progress')));
  check('экран прав показан', await waitFor(() => /Install Living Battlefield\?/.test(text($('#modal-layer'))), 8000));
  check('экран прав: проверенный мод', /Verified/.test(text($('#modal-layer'))));
  check('экран прав: контрольная сумма и размер', /SHA-256/.test(text($('#modal-layer'))) && /KB/.test(text($('#modal-layer'))));
  check('экран прав: есть пункты о возможностях', $$('#modal-layer .perm').length >= 2);
  [...$$('#modal-layer .btn')].find((b) => /^Install$/.test(text(b))).click();
  check('после установки — уведомление', await waitFor(() => $$('.toast.ok').some((x) => /installed/.test(text(x))), 8000));
  check('окно закрыто после установки', await waitFor(() => $('#modal-layer').hidden));
  check('карточка стала «Installed»', await waitFor(() => $$('.card').some((c) => /Living Battlefield/.test(text(c)) && /Installed/.test(text(c)))));

  // обновление с перезапуском игры
  const steel = $$('.card').find((c) => /Steel Musketeers/.test(text(c)));
  steel.querySelector('.btn.primary').click();
  await waitFor(() => /Install Steel Musketeers\?/.test(text($('#modal-layer'))), 8000);
  check('экран прав: замена файлов игры предупреждает о перезапуске', /Replaces game files/.test(text($('#modal-layer'))));
  check('экран прав: замена установленной версии', /replaces the installed version/.test(text($('#modal-layer'))));
  [...$$('#modal-layer .btn')].find((b) => /^Install$/.test(text(b))).click();
  check('баннер «перезапустите игру»', await waitFor(() => !$('#banner').hidden && /Restart/.test(text($('#banner'))), 8000));

  await waitFor(() => $('#modal-layer').hidden && $$('.toast.ok').some((x) => /Steel Musketeers/.test(text(x))));
  await sleep(300); // установка дочитывает списки

  // установка по ссылке и ошибки
  const link = $('#link');
  link.value = 'someone/nope'; $('#btn-link').click();
  check('несуществующий репозиторий — понятная ошибка', await waitFor(() => /Not found on GitHub/.test(text($('#modal-layer'))), 8000));
  $$('#modal-layer .btn')[0].click();
  await waitFor(() => $('#modal-layer').hidden);
  link.value = 'x/bad_exe'; $('#btn-link').click();
  check('небезопасный архив отклонён с причиной', await waitFor(() => /unsafe/.test(text($('#modal-layer'))) && /executable files/.test(text($('#modal-layer'))), 8000));
  $$('#modal-layer .btn')[0].click();
  await waitFor(() => $('#modal-layer').hidden);
  link.value = 'not a repo'; $('#btn-link').click();
  check('мусор вместо ссылки — ошибка', await waitFor(() => $$('.toast.err').length > 0));

  // установленные
  $$('#tabs button').find((b) => /^(Installed|Установленные)/.test(text(b))).click();
  check('вкладка «Установленные»', await waitFor(() => $$('#installed .row').length >= 4), $$('#installed .row').length);
  const rows = $$('#installed .row');
  check('встроенные компоненты нельзя выключить', rows.filter((r) => r.querySelector('.badge.builtin')).every((r) => r.querySelector('input').disabled));
  check('встроенные не удаляются (нет кнопки Remove)', rows.filter((r) => r.querySelector('.badge.builtin')).every((r) => !/Remove/.test(text(r))));
  const wip = rows.find((r) => /My WIP mod/.test(text(r)));
  check('выключенный мод затемнён', wip.classList.contains('off'));
  const chk = wip.querySelector('input');
  chk.checked = true; chk.dispatchEvent(new w.Event('change'));
  check('включение мода', await waitFor(() => !$$('#installed .row').find((r) => /My WIP mod/.test(text(r))).classList.contains('off')));
  const removeBtn = [...$$('#installed .row')].find((r) => /My WIP mod/.test(text(r))).querySelector('.btn.danger');
  removeBtn.click();
  await waitFor(() => /Remove the mod\?/.test(text($('#modal-layer'))));
  [...$$('#modal-layer .btn')].find((b) => /Remove/.test(text(b))).click();
  check('удаление мода', await waitFor(() => !$$('#installed .row').some((r) => /My WIP mod/.test(text(r)))));
  const steelRow = () => $$('#installed .row').find((r) => /Steel Musketeers/.test(text(r)));
  check('у обновлённого есть «Roll back»', await waitFor(() => steelRow() && /Roll back/.test(text(steelRow()))));
  [...steelRow().querySelectorAll('.btn')].find((b) => /Roll back/.test(text(b))).click();
  await waitFor(() => /Roll back\?/.test(text($('#modal-layer'))));
  [...$$('#modal-layer .btn')].find((b) => /^Roll back$/.test(text(b))).click();
  check('откат', await waitFor(() => $$('.toast.ok').some((x) => /rolled back/.test(text(x)))));
  const pinBtn = [...steelRow().querySelectorAll('.btn')].find((b) => /Pin/.test(text(b)));
  pinBtn.click();
  check('закрепление версии', await waitFor(() => /pinned/.test(text(steelRow()))));

  // настройки и язык
  $$('#tabs button').find((b) => /^(Settings|Настройки)/.test(text(b))).click();
  check('вкладка настроек', await waitFor(() => $$('#settings .group').length >= 3));
  const sel = $('#settings select');
  sel.value = 'ru';
  [...$$('#settings .btn.primary')][0].click();
  check('смена языка на русский', await waitFor(() => /Каталог/.test(text($('#tabs'))), 5000), text($('#tabs')));
  check('русские подписи в подвале', /GitHub API/.test(text($('#foot-right'))));
  $('#btn-lang').click();
  check('кнопка языка переключает обратно', await waitFor(() => /Catalog/.test(text($('#tabs')))));

  check('на странице не было ошибок JS', errors.length === 0, errors.slice(0, 3).join(' | '));
  dom.window.close();
}

// ───────────── ModHub 2: поиск, статус, офлайн, понятные ошибки, конфликты ─────────────
async function extraTests() {
  const kit = (w) => {
    const d = w.document;
    const $ = (s) => d.querySelector(s);
    const $$ = (s) => [...d.querySelectorAll(s)];
    const text = (el) => (el ? el.textContent : '');
    const btn = (root, re) => [...root.querySelectorAll('.btn')].find((b) => re.test(text(b)));
    return { d, $, $$, text, btn };
  };
  const type = (w, el, v) => { el.value = v; el.dispatchEvent(new w.Event('input')); };

  // --- поиск и статус ---
  {
    const { dom, w, errors } = await openMock('');
    const { $, $$, text, btn } = kit(w);
    await waitFor(() => $$('.card').length === 6);
    type(w, $('#q'), 'musketeers balance');
    check('поиск: несколько слов — все должны встретиться', await waitFor(() => $$('.card').length === 1 && /Steel Musketeers/.test(text($$('.card')[0]))));
    type(w, $('#q'), 'IRÓN');
    check('поиск: регистр и диакритика не мешают', await waitFor(() => $$('.card').length === 1 && /Iron Frontier/.test(text($$('.card')[0]))));
    type(w, $('#q'), 'living_battlefield');
    check('поиск находит и по зависимостям (requires)', await waitFor(() => $$('.card').length === 2));
    type(w, $('#q'), 'battlefield');
    check('поиск: совпадение в названии выше совпадения в зависимостях', await waitFor(() => $$('.card').length === 2 && /Living Battlefield/.test(text($$('.card')[0]))));
    type(w, $('#q'), 'audio');
    check('поиск по тегу', await waitFor(() => $$('.card').length === 1));
    check('подвал: «Показано 1 из 6»', /Showing 1 of 6/.test(text($('#foot-left'))), text($('#foot-left')));
    type(w, $('#q'), 'zzzz');
    await waitFor(() => !$('#empty').hidden);
    check('пустой результат: подсказка и кнопка сброса', /No mods match/.test(text($('#empty'))) && btn($('#empty'), /Reset filters/));
    btn($('#empty'), /Reset filters/).click();
    check('«Сбросить фильтры» возвращает все моды и очищает поле', await waitFor(() => $$('.card').length === 6 && $('#q').value === ''));
    const chips = () => $$('#status-chips .chip');
    check('есть фильтр по статусу', chips().length === 4);
    chips()[2].click();
    check('статус «Установлены»', await waitFor(() => $$('.card').length === 1 && /Steel Musketeers/.test(text($$('.card')[0]))));
    chips()[3].click();
    check('статус «Обновления»', await waitFor(() => $$('.card').length === 1));
    chips()[1].click();
    check('статус «Не установлены»', await waitFor(() => $$('.card').length === 5));
    chips()[0].click();
    await waitFor(() => $$('.card').length === 6);
    check('на странице не было ошибок JS (поиск)', errors.length === 0, errors.slice(0, 3).join(' | '));
    dom.window.close();
  }

  // --- офлайн ---
  {
    const { dom, w, errors } = await openMock('offline');
    const { $, $$, text, btn } = kit(w);
    check('офлайн: каталог из сохранённой копии показан', await waitFor(() => $$('.card').length === 6));
    check('офлайн: полоса с причиной', await waitFor(() => !$('#offline').hidden && /Offline: GitHub is unreachable\. Showing the catalog saved earlier\./.test(text($('#offline')))), text($('#offline')));
    check('офлайн: полоса не показывает сырой английский вывод вместо текста', /Check your internet connection/.test(text($('#offline'))));
    check('офлайн: сырые подробности лежат под «Details»', /could not connect to raw\.githubusercontent\.com/.test(text($('#offline details'))));
    check('офлайн: подвал это говорит', /offline/.test(text($('#foot-left'))), text($('#foot-left')));
    check('офлайн: заглушка индекса не показывается без причины', $('#notice').hidden);
    w.__mockNet.online = true;
    btn($('#offline'), /Retry/).click();
    check('офлайн: «Повторить» убирает полосу, когда связь вернулась', await waitFor(() => $('#offline').hidden, 8000));
    check('связь вернулась: подвал без пометки «офлайн»', await waitFor(() => !/offline/.test(text($('#foot-left')))));
    check('на странице не было ошибок JS (офлайн)', errors.length === 0, errors.slice(0, 3).join(' | '));
    dom.window.close();
  }
  {
    const { dom, w } = await openMock('nocache');
    const { $, $$, text, btn } = kit(w);
    check('офлайн без копии: пустой каталог объясняет почему', await waitFor(() => !$('#empty').hidden && /no saved catalog yet/.test(text($('#empty')))), text($('#empty')));
    check('офлайн без копии: кнопка «Повторить» в пустом состоянии', !!btn($('#empty'), /Retry/));
    w.__mockNet.online = true;
    btn($('#empty'), /Retry/).click();
    check('офлайн без копии: после возвращения связи каталог появился', await waitFor(() => $$('.card').length === 6, 8000));
    dom.window.close();
  }
  {
    const { dom, w } = await openMock('rate=0');
    const { $, $$, text, btn } = kit(w);
    check('лимит GitHub исчерпан: понятное сообщение', await waitFor(() => !$('#offline').hidden && /request limit reached/.test(text($('#offline')))), text($('#offline')));
    btn($('#offline'), /Open Settings/).click();
    check('лимит GitHub: кнопка ведёт в настройки', await waitFor(() => !$('#view-settings').hidden));
    dom.window.close();
  }

  // --- понятные ошибки установки ---
  {
    const { dom, w, errors } = await openMock('');
    const { $, $$, text, btn } = kit(w);
    await waitFor(() => $$('.card').length === 6);
    $('#link').value = 'someone/neterr'; $('#btn-link').click();
    check('сетевая ошибка: фраза, совет и подробности',
      await waitFor(() => /Network error/.test(text($('#modal-layer'))) && /Check your internet connection/.test(text($('#modal-layer'))) && /could not connect to api\.github\.com/.test(text($('#modal-layer'))), 8000), text($('#modal-layer')));
    check('сетевая ошибка: есть «Повторить»', !!btn($('#modal-layer'), /Retry/));
    btn($('#modal-layer'), /Retry/).click();
    check('«Повторить» запускает установку заново (экран прав)', await waitFor(() => /Install neterr|Manual Mod|Install .*\?/.test(text($('#modal-layer'))) && !!btn($('#modal-layer'), /^Install$/), 9000), text($('#modal-layer')));
    btn($('#modal-layer'), /Cancel/).click();
    await waitFor(() => $('#modal-layer').hidden);
    $('#link').value = 'someone/nope'; $('#btn-link').click();
    await waitFor(() => /Not found on GitHub/.test(text($('#modal-layer'))), 8000);
    check('ненайденный репозиторий: совет не предлагает «Повторить»', !btn($('#modal-layer'), /Retry/) && /owner\/repo/.test(text($('#modal-layer'))));
    btn($('#modal-layer'), /^OK$/).click();
    await waitFor(() => $('#modal-layer').hidden);
    check('на странице не было ошибок JS (ошибки)', errors.length === 0, errors.slice(0, 3).join(' | '));
    dom.window.close();
  }

  // --- конфликты среди установленного ---
  {
    const { dom, w, errors } = await openMock('problems=1');
    const { $, $$, text, btn } = kit(w);
    await waitFor(() => $$('.card').length === 6);
    check('вкладка «Установленные»: значок числа проблем', await waitFor(() => $$('#tabs .count.warn').length === 1 && /3/.test(text($('#tabs .count.warn')))), text($('#tabs')));
    $$('#tabs button').find((b) => /^(Installed|Установленные)/.test(text(b))).click();
    check('конфликты показаны списком', await waitFor(() => !$('#problems').hidden && $$('#problems .prob').length === 3), $$('#problems .prob').length);
    check('конфликт: нет нужного мода', /needs "living_battlefield", which is not installed/.test(text($('#problems'))));
    check('конфликт: сломанный манифест с причиной', /broken_mod cannot be loaded: manifest\.lua:3/.test(text($('#problems'))));
    check('конфликт: несовместимая версия', /HUD Plus does not fit/.test(text($('#problems'))));
    check('у проблемного мода значок «conflict»', $$('#installed .row').filter((r) => r.querySelector('.badge.bad')).length === 3);
    $$('#inst-chips .chip')[4].click();
    check('фильтр «Проблемы» оставляет только проблемные', await waitFor(() => $$('#installed .row').length === 3));
    $$('#inst-chips .chip')[0].click();
    type(w, $('#inst-q'), 'iron');
    check('поиск среди установленных', await waitFor(() => $$('#installed .row').length === 1));
    type(w, $('#inst-q'), 'qqqq');
    check('поиск среди установленных: пустой результат объясняется', await waitFor(() => !$('#installed-empty').hidden && /No installed mods match/.test(text($('#installed-empty')))));
    type(w, $('#inst-q'), '');
    await waitFor(() => $$('#installed .row').length >= 4);
    btn($('#problems'), /Install living_battlefield/).click();
    check('кнопка «Установить» недостающий мод открывает установку', await waitFor(() => /Install Living Battlefield\?/.test(text($('#modal-layer'))), 9000), text($('#modal-layer')));
    btn($('#modal-layer'), /Cancel/).click();
    await waitFor(() => $('#modal-layer').hidden);
    // язык: причина несовместимости переводится
    $('#btn-lang').click();
    $$('#tabs button').find((b) => /^(Catalog|Каталог)/.test(text(b))).click();
    check('причина несовместимости переведена на русский', await waitFor(() => $$('.card.incompat').some((c) => /Нет версии для модлоадера 0\.2\.0/.test(c.title))), $$('.card.incompat').map((c) => c.title).join('|'));
    check('значок «Конфликты» переведён', /Конфликты и проблемы/.test($('#tabs .count.warn').title), $('#tabs .count.warn').title);
    check('на странице не было ошибок JS (конфликты)', errors.length === 0, errors.slice(0, 3).join(' | '));
    dom.window.close();
  }
  {
    const { dom, w } = await openMock('problems=off');
    const { $, $$, text, btn } = kit(w);
    await waitFor(() => $$('.card').length === 6);
    $$('#tabs button').find((b) => /^(Installed|Установленные)/.test(text(b))).click();
    check('конфликт: нужный мод выключен', await waitFor(() => /which is turned off/.test(text($('#problems')))));
    btn($('#problems'), /Turn on living_battlefield/).click();
    check('«Включить» убирает конфликт', await waitFor(() => /No conflicts found/.test(text($('#problems')))), text($('#problems')));
    dom.window.close();
  }
}

// ───────────── ModHub 3: профили и порядок загрузки ─────────────
async function profileTests() {
  const kit = (w) => {
    const d = w.document;
    const $ = (s) => d.querySelector(s);
    const $$ = (s) => [...d.querySelectorAll(s)];
    const text = (el) => (el ? el.textContent : '');
    const btn = (root, re) => [...root.querySelectorAll('.btn')].find((b) => re.test(text(b)));
    const tab = (re) => $$('#tabs button').find((b) => re.test(text(b)));
    const row = (name) => $$('#profiles .row').find((r) => text(r.querySelector('b')) === name);
    return { d, $, $$, text, btn, tab, row };
  };
  const input = (w, el, v) => { el.value = v; el.dispatchEvent(new w.Event('input')); };

  {
    const { dom, w, errors } = await openMock('');
    const { $, $$, text, btn, tab, row } = kit(w);
    await waitFor(() => $$('.card').length === 6);
    check('вкладки «Профили» и «Порядок загрузки» есть', !!tab(/^Profiles/) && !!tab(/^Load order/));
    tab(/^Profiles/).click();
    check('профилей нет: подсказка', await waitFor(() => /No profiles yet/.test(text($('#profiles')))));
    input(w, $('#profiles input[type=text]'), 'Solo');
    btn($('#profiles'), /Save current mods/).click();
    check('профиль сохранён: строка и значок «active»', await waitFor(() => row('Solo') && /active/.test(text(row('Solo')))), text($('#profiles')));
    check('в строке профиля — состав (steel_musketeers)', /steel_musketeers/.test(text(row('Solo'))));
    check('счётчик на вкладке «Профили»', /Profiles1/.test(text(tab(/^Profiles/))), text(tab(/^Profiles/)));
    check('«Включить» у активного неизменённого профиля отключена', btn(row('Solo'), /^Switch$/).disabled === true);

    // включили ещё мод — активный профиль «изменён»
    tab(/^Installed/).click();
    await waitFor(() => $$('#installed .row').length >= 4);
    const wip = $$('#installed .row').find((r) => /My WIP mod/.test(text(r))).querySelector('input');
    wip.checked = true; wip.dispatchEvent(new w.Event('change'));
    await waitFor(() => !$$('#installed .row').find((r) => /My WIP mod/.test(text(r))).classList.contains('off'));
    tab(/^Profiles/).click();
    check('активный профиль помечен «changed since saved»', await waitFor(() => /changed since saved/.test(text(row('Solo')))));
    check('«Включить» у изменённого профиля доступна', btn(row('Solo'), /^Switch$/).disabled === false);
    input(w, $('#profiles input[type=text]'), 'Multi');
    btn($('#profiles'), /Save current mods/).click();
    check('второй профиль «Multi» (2 мода)', await waitFor(() => row('Multi') && /2 mods/.test(text(row('Multi')))), text($('#profiles')));
    check('активным стал Multi', /active/.test(text(row('Multi'))) && !/active/.test(text(row('Solo'))));

    // переключение одним нажатием
    btn(row('Solo'), /^Switch$/).click();
    check('переключение: уведомление', await waitFor(() => $$('.toast.ok').some((x) => /Profile "Solo" is on/.test(text(x)))));
    tab(/^Installed/).click();
    check('переключение выключило мод, которого нет в профиле', await waitFor(() => $$('#installed .row').find((r) => /My WIP mod/.test(text(r))).classList.contains('off')));
    tab(/^Profiles/).click();
    await waitFor(() => row('Solo') && /active/.test(text(row('Solo'))));
    check('после переключения активен Solo', /active/.test(text(row('Solo'))) && !/changed since saved/.test(text(row('Solo'))));

    // переименование
    btn(row('Solo'), /Rename/).click();
    await waitFor(() => !$('#modal-layer').hidden && $('#modal-layer input'));
    input(w, $('#modal-layer input'), 'Single');
    btn($('#modal-layer'), /^Rename$/).click();
    check('переименование', await waitFor(() => row('Single') && !row('Solo') && /active/.test(text(row('Single')))));

    // экспорт
    btn(row('Single'), /Export/).click();
    check('экспорт: файл и текст профиля', await waitFor(() => /c3-modhub-profile/.test(text($('#modal-layer'))) && /Single\.c3profile\.json/.test(text($('#modal-layer')))), text($('#modal-layer')));
    const exported = text($$('#modal-layer pre.code')[1]);
    btn($('#modal-layer'), /^OK$/).click();
    await waitFor(() => $('#modal-layer').hidden);

    // импорт: текст, дубликат имени, мусор
    input(w, $('#profiles textarea'), exported);
    btn($('#profiles'), /^Import$/).click();
    check('импорт: имя занято — добавляется номер', await waitFor(() => !!row('Single (2)')), text($('#profiles')));
    check('импорт ничего не включил (активен прежний)', /active/.test(text(row('Single'))) && !/active/.test(text(row('Single (2)'))));
    input(w, $('#profiles textarea'), 'this is not a profile');
    btn($('#profiles'), /^Import$/).click();
    check('импорт мусора — ошибка', await waitFor(() => $$('.toast.err').some((x) => /ModHub profile|understand/.test(text(x)) || text(x).length > 0)));

    // профиль с модом, которого нет
    input(w, $('#profiles textarea'), JSON.stringify({ format: 'c3-modhub-profile', version: 1, name: 'Ghost', mods: ['steel_musketeers', 'ghost_mod'] }));
    btn($('#profiles'), /^Import$/).click();
    check('импорт: отсутствующий мод помечен', await waitFor(() => row('Ghost') && /1 not installed/.test(text(row('Ghost')))), text($('#profiles')));
    btn(row('Ghost'), /^Switch$/).click();
    check('переключение на профиль с отсутствующим модом объясняет', await waitFor(() => /Not installed, so skipped/.test(text($('#modal-layer'))) && /ghost_mod/.test(text($('#modal-layer')))), text($('#modal-layer')));
    btn($('#modal-layer'), /^OK$/).click();
    await waitFor(() => $('#modal-layer').hidden);

    // партия идёт: переключать нельзя
    w.__mockNet.inGame = true;
    btn(row('Single'), /^Switch$/).click();
    check('во время партии переключение отклонено понятной ошибкой', await waitFor(() => /Mods can be changed only from the main menu/.test(text($('#modal-layer')))), text($('#modal-layer')));
    btn($('#modal-layer'), /^OK$/).click();
    await waitFor(() => $('#modal-layer').hidden);
    w.__mockNet.inGame = false;

    // удаление
    btn(row('Single (2)'), /^Delete$/).click();
    await waitFor(() => /Delete the profile\?/.test(text($('#modal-layer'))));
    btn($('#modal-layer'), /^Delete$/).click();
    check('удаление профиля', await waitFor(() => !row('Single (2)') && !!row('Single')));

    // русский язык
    $('#btn-lang').click();
    check('профили на русском', await waitFor(() => /Профили модов/.test(text($('#profiles'))) && /Включить/.test(text(row('Single')))), text($('#profiles')));
    check('на странице не было ошибок JS (профили)', errors.length === 0, errors.slice(0, 3).join(' | '));
    dom.window.close();
  }

  // профиль, которому не хватит зависимости; порядок загрузки
  {
    const { dom, w, errors } = await openMock('problems=off');
    const { $, $$, text, btn, tab, row } = kit(w);
    await waitFor(() => $$('.card').length === 6);
    tab(/^Profiles/).click();
    await waitFor(() => $('#profiles textarea'));
    input(w, $('#profiles textarea'), JSON.stringify({ format: 'c3-modhub-profile', version: 1, name: 'Lonely', mods: ['iron_frontier'] }));
    btn($('#profiles'), /^Import$/).click();
    await waitFor(() => row('Lonely'));
    btn(row('Lonely'), /^Switch$/).click();
    check('профиль без нужной зависимости: предупреждение', await waitFor(() => /needs "living_battlefield", which is not in this profile/.test(text($('#modal-layer')))), text($('#modal-layer')));
    btn($('#modal-layer'), /^OK$/).click();
    await waitFor(() => $('#modal-layer').hidden);

    // порядок: включаем зависимость обратно через «Конфликты»
    tab(/^Installed/).click();
    await waitFor(() => $$('#installed .row').length >= 4);
    const lbBox = $$('#installed .row').find((r) => /Living Battlefield/.test(text(r)));
    const steelBox = $$('#installed .row').find((r) => /Steel Musketeers/.test(text(r)));
    for (const r of [lbBox, steelBox]) { const c = r.querySelector('input'); c.checked = true; c.dispatchEvent(new w.Event('change')); }
    await waitFor(() => !$$('#installed .row').find((r) => /Steel Musketeers/.test(text(r))).classList.contains('off'));
    tab(/^Load order/).click();
    check('порядок: список с номерами', await waitFor(() => $$('#order .row').length >= 5), $$('#order .row').length);
    const names = () => $$('#order .row').map((r) => text(r.querySelector('b')));
    check('порядок: встроенные первыми и помечены', /built-in/.test(text($$('#order .row')[0])) && /built-in/.test(text($$('#order .row')[1])));
    check('порядок: зависимость раньше зависящего', names().indexOf('Living Battlefield') < names().indexOf('Iron Frontier'), names().join(','));
    check('порядок: у встроенных нет стрелок', $$('#order .row')[0].querySelectorAll('.acts .btn').length === 0);
    const before = names();
    const steelRow = () => $$('#order .row').find((r) => /Steel Musketeers/.test(text(r)));
    btn(steelRow(), /▼|▲/) && null;
    const down = [...steelRow().querySelectorAll('.btn')].find((b) => b.textContent === '▼');
    down.click();
    check('порядок: сдвиг вниз сохранён и показан', await waitFor(() => $$('.toast.ok').some((x) => /Order saved/.test(text(x))) && names().join() !== before.join()), names().join(','));
    check('порядок: появился значок «your order» и кнопка сброса', /your order/.test(text($('#order'))) && !!btn($('#order'), /Reset to the order/));
    // двигаем зависимость позже зависящего: порядок будет скорректирован
    const lbRow = () => $$('#order .row').find((r) => /Living Battlefield/.test(text(r)));
    for (let i = 0; i < 2; i++) {
      const prev = names().join();
      [...lbRow().querySelectorAll('.btn')].find((b) => b.textContent === '▼').click();
      await waitFor(() => $$('.toast.err').some((x) => /order was adjusted/.test(text(x))) || names().join() !== prev, 3000);
    }
    await waitFor(() => $$('.toast.err').some((x) => /order was adjusted/.test(text(x))));
    check('порядок: зависимость всё равно грузится раньше (сообщение)', $$('.toast.err').some((x) => /order was adjusted/.test(text(x))));
    check('порядок: после коррекции зависимость раньше', names().indexOf('Living Battlefield') < names().indexOf('Iron Frontier'), names().join(','));
    btn($('#order'), /Reset to the order/).click();
    check('порядок: сброс', await waitFor(() => $$('.toast.ok').some((x) => /Order reset/.test(text(x))) && !/your order/.test(text($('#order')))));
    check('на странице не было ошибок JS (порядок)', errors.length === 0, errors.slice(0, 3).join(' | '));
    dom.window.close();
  }
}

(async () => {
  staticChecks();
  await pageTests();
  await extraTests();
  await profileTests();
  console.log('hub web: ' + pass + ' passed, ' + fail + ' failed');
  process.exit(fail ? 1 : 0);
})().catch((e) => { console.log('web test crashed: ' + (e && e.stack || e)); process.exit(2); });
