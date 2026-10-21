// Cine Studio — страница управления кинематографом (cine, api/77_cine.lua).
//
// Страница работает в окружении консоли и cine не видит. Команды уходят в почтовый ящик bridge (канал
// "cinestudio"), их разбирает builtin/cinestudio/client.lua; состояние приходит обратно вызовами
// cineStudio.onState(...) и cineStudio.onOverlay(...) (web.eval). Весь текст — только через textContent.
'use strict';
(function () {
  const $ = (id) => document.getElementById(id);
  const arr = (x) => (Array.isArray(x) ? x : []); // json.encode пустой таблицы даёт {}, а не []
  const CHANNEL = 'cinestudio';

  // ───────────── язык ─────────────
  const I18N = {
    ru: {
      'title': 'Cine Studio', 'lang': 'УК',
      'status.ok': 'В партии · {net}', 'status.menu': 'Не в партии: камера недоступна',
      'path.h': 'Путь камеры', 'path.name': 'имя пути (a-z, 0-9, _ -)', 'path.new': 'Новый', 'path.load': 'Загрузить',
      'path.delete': 'Удалить', 'path.sure': 'Точно?', 'path.dt': 'через, с', 'path.add': '＋ Ключ (текущая камера)',
      'path.save': 'Сохранить', 'path.none': 'Пути нет — создайте новый или загрузите', 'path.info': '{name}: ключей {n}, {d} с',
      'path.nosaved': '— сохранённых нет —', 'path.badname': 'Имя: латиница, цифры, _ и -, до 40 знаков',
      'key.go': 'Показать этот ключ', 'key.upd': 'Заменить текущей камерой', 'key.del': 'Удалить ключ',
      'play.h': 'Воспроизведение', 'play.play': 'Играть', 'play.pause': 'Пауза', 'play.resume': 'Дальше', 'play.stop': 'Стоп',
      'play.loop': 'Петля', 'play.bars': 'Полосы', 'play.fade': 'Затемнение',
      'dir.h': 'Режиссёр и килкам', 'dir.battle': 'Бой', 'dir.follow': 'За выделенным', 'dir.orbit': 'Облёт точки',
      'dir.start': 'Старт', 'dir.stop': 'Стоп', 'dir.active': 'Работает: {style}', 'dir.idle': 'Выключен',
      'kill.on': 'Килкам (гибель выделенного)', 'kill.slow': 'с замедлением (одиночная)',
      'fx.h': 'Оверлей', 'fx.bars': 'Полосы', 'fx.black': 'В чёрное', 'fx.clear': 'Из чёрного', 'fx.slow': 'Слоу-мо 2 с',
      'fx.title': 'Заголовок титра', 'fx.sub': 'Подпись', 'fx.show': 'Показать',
      'photo.h': 'Фоторежим', 'photo.enter': 'Войти', 'photo.exit': 'Выйти', 'photo.name': 'имя снимка (можно пустым)',
      'photo.shot': 'Снимок', 'photo.saved': 'Сохранено: {path}', 'photo.hint': 'Ctrl+Shift+P — снимок, Ctrl+Shift+C — выход',
      'look.saturation': 'Насыщенность', 'look.contrast': 'Контраст', 'look.brightness': 'Яркость', 'look.bloom': 'Свечение',
      'look.vignetteInner': 'Виньетка (внутр.)', 'look.vignetteOuter': 'Виньетка (внеш.)',
      'hotkeys': 'Ctrl+Shift+C — окно · Ctrl+Shift+K — ключ из камеры · Ctrl+Shift+P — фото',
      'err.send': 'Не удалось отправить команду: {msg}',
    },
    uk: {
      'title': 'Cine Studio', 'lang': 'EN',
      'status.ok': 'У партії · {net}', 'status.menu': 'Не в партії: камера недоступна',
      'path.h': 'Шлях камери', 'path.name': "ім'я шляху (a-z, 0-9, _ -)", 'path.new': 'Новий', 'path.load': 'Завантажити',
      'path.delete': 'Видалити', 'path.sure': 'Точно?', 'path.dt': 'через, с', 'path.add': '＋ Ключ (поточна камера)',
      'path.save': 'Зберегти', 'path.none': 'Шляху немає — створіть новий або завантажте', 'path.info': '{name}: ключів {n}, {d} с',
      'path.nosaved': '— збережених немає —', 'path.badname': "Ім'я: латиниця, цифри, _ та -, до 40 знаків",
      'key.go': 'Показати цей ключ', 'key.upd': 'Замінити поточною камерою', 'key.del': 'Видалити ключ',
      'play.h': 'Відтворення', 'play.play': 'Грати', 'play.pause': 'Пауза', 'play.resume': 'Далі', 'play.stop': 'Стоп',
      'play.loop': 'Петля', 'play.bars': 'Смуги', 'play.fade': 'Затемнення',
      'dir.h': 'Режисер і кілкам', 'dir.battle': 'Бій', 'dir.follow': 'За виділеним', 'dir.orbit': 'Облітання точки',
      'dir.start': 'Старт', 'dir.stop': 'Стоп', 'dir.active': 'Працює: {style}', 'dir.idle': 'Вимкнено',
      'kill.on': 'Кілкам (загибель виділеного)', 'kill.slow': 'із сповільненням (одинак)',
      'fx.h': 'Оверлей', 'fx.bars': 'Смуги', 'fx.black': 'У чорне', 'fx.clear': 'З чорного', 'fx.slow': 'Слоу-мо 2 с',
      'fx.title': 'Заголовок титру', 'fx.sub': 'Підпис', 'fx.show': 'Показати',
      'photo.h': 'Фоторежим', 'photo.enter': 'Увійти', 'photo.exit': 'Вийти', 'photo.name': "ім'я знімка (можна порожнім)",
      'photo.shot': 'Знімок', 'photo.saved': 'Збережено: {path}', 'photo.hint': 'Ctrl+Shift+P — знімок, Ctrl+Shift+C — вихід',
      'look.saturation': 'Насиченість', 'look.contrast': 'Контраст', 'look.brightness': 'Яскравість', 'look.bloom': 'Сяйво',
      'look.vignetteInner': 'Віньєтка (внутр.)', 'look.vignetteOuter': 'Віньєтка (зовн.)',
      'hotkeys': 'Ctrl+Shift+C — вікно · Ctrl+Shift+K — ключ з камери · Ctrl+Shift+P — фото',
      'err.send': 'Не вдалося надіслати команду: {msg}',
    },
    en: {
      'title': 'Cine Studio', 'lang': 'РУ',
      'status.ok': 'In match · {net}', 'status.menu': 'Not in a match: the camera is unavailable',
      'path.h': 'Camera path', 'path.name': 'path name (a-z, 0-9, _ -)', 'path.new': 'New', 'path.load': 'Load',
      'path.delete': 'Delete', 'path.sure': 'Sure?', 'path.dt': 'after, s', 'path.add': '+ Key (current camera)',
      'path.save': 'Save', 'path.none': 'No path — create a new one or load one', 'path.info': '{name}: {n} keys, {d} s',
      'path.nosaved': '— nothing saved —', 'path.badname': 'Name: latin letters, digits, _ and -, up to 40 characters',
      'key.go': 'Show this key', 'key.upd': 'Replace with the current camera', 'key.del': 'Delete key',
      'play.h': 'Playback', 'play.play': 'Play', 'play.pause': 'Pause', 'play.resume': 'Resume', 'play.stop': 'Stop',
      'play.loop': 'Loop', 'play.bars': 'Letterbox', 'play.fade': 'Fades',
      'dir.h': 'Director & killcam', 'dir.battle': 'Battle', 'dir.follow': 'Follow selected', 'dir.orbit': 'Orbit point',
      'dir.start': 'Start', 'dir.stop': 'Stop', 'dir.active': 'Running: {style}', 'dir.idle': 'Off',
      'kill.on': 'Killcam (selected unit dies)', 'kill.slow': 'with slow-motion (single-player)',
      'fx.h': 'Overlay', 'fx.bars': 'Letterbox', 'fx.black': 'Fade out', 'fx.clear': 'Fade in', 'fx.slow': 'Slow-mo 2 s',
      'fx.title': 'Title text', 'fx.sub': 'Subtitle', 'fx.show': 'Show',
      'photo.h': 'Photo mode', 'photo.enter': 'Enter', 'photo.exit': 'Exit', 'photo.name': 'shot name (optional)',
      'photo.shot': 'Shot', 'photo.saved': 'Saved: {path}', 'photo.hint': 'Ctrl+Shift+P — shot, Ctrl+Shift+C — exit',
      'look.saturation': 'Saturation', 'look.contrast': 'Contrast', 'look.brightness': 'Brightness', 'look.bloom': 'Bloom',
      'look.vignetteInner': 'Vignette (inner)', 'look.vignetteOuter': 'Vignette (outer)',
      'hotkeys': 'Ctrl+Shift+C — window · Ctrl+Shift+K — key from camera · Ctrl+Shift+P — photo',
      'err.send': 'Could not send the command: {msg}',
    },
  };
  window.CINE_I18N = I18N;

  let lang = 'en';
  try { const nl = navigator.language || ''; lang = /^ru/i.test(nl) ? 'ru' : /^(uk|ua)/i.test(nl) ? 'uk' : 'en'; } catch (e) { /* без navigator */ }
  try { const saved = localStorage.getItem('cinestudio.lang'); if (saved === 'ru' || saved === 'en' || saved === 'uk') lang = saved; } catch (e) { /* без хранилища */ }

  function t(key, vars) {
    let s = (I18N[lang] && I18N[lang][key]) || I18N.en[key] || key;
    if (vars) for (const k of Object.keys(vars)) s = s.split('{' + k + '}').join(String(vars[k]));
    return s;
  }

  // ───────────── связь с client.lua ─────────────
  let S = null;            // последнее состояние от client.lua
  let overlay = null;      // последнее состояние оверлея
  let localError = null;

  function post(cmd, args) {
    const msg = Object.assign({ cmd }, args || {});
    let p;
    try { p = game.api('bridge.post', CHANNEL, JSON.stringify(msg)); } catch (e) { p = Promise.reject(e); }
    return Promise.resolve(p).catch((e) => { showError(t('err.send', { msg: (e && e.message) || String(e) })); });
  }

  function showError(text) {
    localError = text;
    renderError();
  }

  function renderError() {
    const box = $('error');
    const text = localError || (S && S.error) || '';
    box.hidden = !text;
    box.textContent = text;
  }

  // ───────────── разметка ─────────────
  function applyLang() {
    document.documentElement.lang = lang;
    for (const node of document.querySelectorAll('[data-i]')) node.textContent = t(node.getAttribute('data-i'));
    for (const node of document.querySelectorAll('[data-ph]')) node.setAttribute('placeholder', t(node.getAttribute('data-ph')));
    $('h-title').textContent = t('title');
    $('btn-lang').textContent = t('lang');
    $('hotkeys').textContent = t('hotkeys');
    for (const [id, key] of LOOKS) {
      const nm = document.querySelector('#look-' + id + ' .nm');
      if (nm) nm.textContent = t(key);
    }
    lastSig.keys = lastSig.saved = null;
    if (S) render();
    else $('path-info').textContent = t('path.none');
  }

  function el(tag, props, children) {
    const n = document.createElement(tag);
    if (props) for (const k of Object.keys(props)) {
      if (k === 'text') n.textContent = props[k];
      else if (k === 'class') n.className = props[k];
      else if (k === 'title') n.title = props[k];
      else if (k === 'on') for (const ev of Object.keys(props.on)) n.addEventListener(ev, props.on[ev]);
      else n.setAttribute(k, props[k]);
    }
    if (children) for (const c of children) n.appendChild(c);
    return n;
  }

  // ползунки фоторежима: [поле, ключ перевода, мин, макс, шаг]
  const LOOK_DEFS = [
    ['saturation', 'look.saturation', 0, 2, 0.01], ['contrast', 'look.contrast', 0, 2, 0.01],
    ['brightness', 'look.brightness', 0, 2, 0.01], ['bloom', 'look.bloom', 0, 1, 0.01],
    ['vignetteInner', 'look.vignetteInner', 0, 2, 0.01], ['vignetteOuter', 'look.vignetteOuter', 0, 3, 0.01],
  ];
  const LOOKS = LOOK_DEFS.map((d) => [d[0], d[1]]);

  const lastSig = { keys: null, saved: null };
  let dragging = false;    // ползунок времени в руках
  let lookDrag = null;     // ползунок фоторежима в руках
  let sureTimer = 0;

  function buildLooks() {
    const host = $('looks');
    for (const d of LOOK_DEFS) {
      const [id, key, min, max, step] = d;
      const input = el('input', { type: 'range', min: String(min), max: String(max), step: String(step), value: '1' });
      const val = el('span', { class: 'val', text: '' });
      let last = 0;
      input.addEventListener('input', () => {
        val.textContent = Number(input.value).toFixed(2);
        const now = Date.now();
        if (now - last < 60) return; // не заваливаем почту: достаточно ~15 команд в секунду
        last = now;
        post('photoLook', { [id]: Number(input.value) });
      });
      input.addEventListener('change', () => post('photoLook', { [id]: Number(input.value) }));
      input.addEventListener('pointerdown', () => { lookDrag = id; });
      input.addEventListener('pointerup', () => { lookDrag = null; });
      host.appendChild(el('div', { class: 'look', id: 'look-' + id }, [el('span', { class: 'nm', text: t(key) }), input, val]));
    }
  }

  // ───────────── отрисовка состояния ─────────────
  function fmt(n, d) { return typeof n === 'number' && isFinite(n) ? n.toFixed(d === undefined ? 1 : d) : '–'; }

  function renderKeys(path) {
    const sig = JSON.stringify(path ? path.keys : null);
    const host = $('keys');
    if (sig === lastSig.keys) return;
    if (host.contains(document.activeElement) && document.activeElement.tagName === 'INPUT') return; // не сбиваем ввод
    lastSig.keys = sig;
    host.textContent = '';
    if (!path) return;
    arr(path.keys).forEach((k, idx) => {
      const i = idx + 1;
      const tin = el('input', { type: 'number', class: 'num', min: '0', step: '0.5', value: String(Math.round(k.t * 100) / 100) });
      tin.addEventListener('change', () => post('setKeyTime', { i, t: Number(tin.value) }));
      const yawDeg = typeof k.yaw === 'number' ? Math.round((k.yaw * 180) / Math.PI) : 0;
      host.appendChild(el('div', { class: 'key' }, [
        el('span', { class: 'n', text: String(i) }), tin,
        el('span', { class: 'sum', text: fmt(k.x, 0) + ', ' + fmt(k.z, 0) + ' · d ' + fmt(k.dist, 0) + ' · ' + yawDeg + '°' }),
        el('button', { type: 'button', text: '◉', title: t('key.go'), on: { click: () => post('goKey', { i }) } }),
        el('button', { type: 'button', text: '⟲', title: t('key.upd'), on: { click: () => post('updateKey', { i }) } }),
        el('button', { type: 'button', class: 'warn', text: '✕', title: t('key.del'), on: { click: () => post('delKey', { i }) } }),
      ]));
    });
  }

  function renderSaved(saved) {
    const list = arr(saved);
    const sig = JSON.stringify(list);
    if (sig === lastSig.saved) return;
    lastSig.saved = sig;
    const sel = $('sel-saved');
    const prev = sel.value;
    sel.textContent = '';
    if (!list.length) {
      sel.appendChild(el('option', { value: '', text: t('path.nosaved') }));
    } else {
      for (const name of list) sel.appendChild(el('option', { value: String(name), text: String(name) }));
      if (list.includes(prev)) sel.value = prev;
    }
  }

  function setOn(btn, on) { btn.classList.toggle('on', !!on); }

  function render() {
    if (!S) return;
    const inGame = !!S.inGame;
    const play = S.play || {};
    const path = S.path || null;
    const nKeys = path ? arr(path.keys).length : 0;
    const dur = path ? Number(path.duration) || 0 : 0;

    $('status').textContent = inGame ? t('status.ok', { net: S.net || '' }) : t('status.menu');
    renderError();

    $('path-info').textContent = path ? t('path.info', { name: path.name, n: nKeys, d: fmt(dur, 1) }) : t('path.none');
    renderKeys(path);
    renderSaved(S.saved);
    $('btn-addkey').disabled = !inGame;
    $('btn-save').disabled = !path || nKeys < 1;
    $('btn-load').disabled = !arr(S.saved).length;
    $('btn-del').disabled = !arr(S.saved).length;

    $('btn-play').disabled = !inGame || nKeys < 2;
    $('btn-pause').disabled = !play.playing;
    $('btn-pause').textContent = play.paused ? t('play.resume') : t('play.pause');
    $('btn-stop').disabled = !play.playing;
    const scrub = $('rng-scrub');
    scrub.max = String(Math.max(dur, 0.01));
    scrub.disabled = !inGame || nKeys < 2;
    if (!dragging && play.playing) scrub.value = String(play.t || 0);
    $('lbl-time').textContent = (play.playing ? fmt(play.t, 1) : fmt(Number(scrub.value), 1)) + ' / ' + fmt(dur, 1);

    const dir = S.director || {};
    $('dir-info').textContent = dir.on ? t('dir.active', { style: t('dir.' + dir.style) }) : t('dir.idle');
    $('btn-dir-start').disabled = !inGame;
    $('btn-dir-stop').disabled = !dir.on;
    setOn($('btn-dir-start'), dir.on);
    const kill = $('chk-kill');
    if (document.activeElement !== kill) kill.checked = !!S.killcam;
    $('chk-kill-slow').disabled = !S.canSlowmo;
    $('btn-slow').disabled = !inGame || !S.canSlowmo;

    $('btn-photo-on').disabled = !inGame || !!S.photo;
    $('btn-photo-off').disabled = !S.photo;
    $('btn-shot').disabled = !S.photo;
    $('looks').hidden = !S.photo;
    if (S.photo && S.look) {
      for (const d of LOOK_DEFS) {
        const id = d[0];
        const v = S.look[id];
        const row = $('look-' + id);
        if (!row || typeof v !== 'number' || lookDrag === id) continue;
        const input = row.querySelector('input');
        input.value = String(v);
        row.querySelector('.val').textContent = v.toFixed(2);
      }
    }
    $('shot-info').textContent = S.lastShot ? t('photo.saved', { path: S.lastShot }) : (S.photo ? t('photo.hint') : '');
    updatePanelVisibility();
  }

  function updatePanelVisibility() {
    const hide = (S && S.mode === 'overlay') || (overlay && overlay.hidden);
    $('panel').hidden = !!hide;
  }

  // ───────────── оверлей ─────────────
  function onOverlay(st) {
    overlay = st || {};
    const bars = Math.max(0, Math.min(0.3, Number(overlay.bars) || 0));
    $('bar-top').style.height = (bars * 100) + 'vh';
    $('bar-bottom').style.height = (bars * 100) + 'vh';
    const fade = Math.max(0, Math.min(1, Number(overlay.fade) || 0));
    const fadeEl = $('fade');
    fadeEl.style.opacity = String(fade);
    fadeEl.style.background = overlay.fadeColor === 'white' ? '#fff' : '#000';
    const title = overlay.title;
    const box = $('title');
    if (title && typeof title.text === 'string') {
      $('title-main').textContent = title.text;
      $('title-sub').textContent = typeof title.sub === 'string' ? title.sub : '';
      box.style.opacity = String(Math.max(0, Math.min(1, Number(title.alpha) || 0)));
    } else {
      box.style.opacity = '0';
      $('title-main').textContent = '';
      $('title-sub').textContent = '';
    }
    setOn($('btn-bars'), bars > 0.01);
    updatePanelVisibility();
  }

  // ───────────── обработчики ─────────────
  const NAME_RE = /^[A-Za-z0-9_-]{1,40}$/;

  function wire() {
    $('btn-close').addEventListener('click', () => { try { game.keyboard(false); } catch (e) { /* без моста */ } game.close(); });
    $('btn-lang').addEventListener('click', () => {
      lang = ({ ru: 'uk', uk: 'en' })[lang] || 'ru'; // ru → uk → en → ru
      try { localStorage.setItem('cinestudio.lang', lang); } catch (e) { /* без хранилища */ }
      applyLang();
    });

    $('btn-new').addEventListener('click', () => {
      const name = $('in-name').value.trim();
      if (!NAME_RE.test(name)) return showError(t('path.badname'));
      localError = null;
      post('newPath', { name });
    });
    $('btn-load').addEventListener('click', () => { const n = $('sel-saved').value; if (n) post('loadPath', { name: n }); });
    $('sel-saved').addEventListener('change', () => { const n = $('sel-saved').value; if (n) post('selectPath', { name: n }); });
    $('btn-del').addEventListener('click', () => {
      const n = $('sel-saved').value;
      if (!n) return;
      const btn = $('btn-del');
      if (btn.dataset.armed === n) {
        clearTimeout(sureTimer);
        delete btn.dataset.armed;
        btn.textContent = t('path.delete');
        post('deletePath', { name: n });
      } else {
        btn.dataset.armed = n;
        btn.textContent = t('path.sure');
        clearTimeout(sureTimer);
        sureTimer = setTimeout(() => { delete btn.dataset.armed; btn.textContent = t('path.delete'); }, 3000);
      }
    });
    $('btn-addkey').addEventListener('click', () => post('addKey', { dt: Number($('in-dt').value) || 3 }));
    $('btn-save').addEventListener('click', () => post('savePath'));

    $('btn-play').addEventListener('click', () => post('play', {
      speed: Number($('sel-speed').value) || 1, loop: $('chk-loop').checked, letterbox: $('chk-bars').checked, fade: $('chk-fade').checked,
    }));
    $('btn-pause').addEventListener('click', () => post('pause', { on: !(S && S.play && S.play.paused) }));
    $('btn-stop').addEventListener('click', () => post('stop'));
    $('sel-speed').addEventListener('change', () => { if (S && S.play && S.play.playing) post('speed', { v: Number($('sel-speed').value) || 1 }); });

    const scrub = $('rng-scrub');
    let lastScrub = 0;
    const sendScrub = () => {
      const tt = Number(scrub.value) || 0;
      post(S && S.play && S.play.playing ? 'seek' : 'previewAt', { t: tt });
      $('lbl-time').textContent = fmt(tt, 1) + ' / ' + fmt(S && S.path ? S.path.duration : 0, 1);
    };
    scrub.addEventListener('pointerdown', () => { dragging = true; });
    scrub.addEventListener('pointerup', () => { dragging = false; });
    scrub.addEventListener('input', () => {
      const now = Date.now();
      if (now - lastScrub < 60) return;
      lastScrub = now;
      sendScrub();
    });
    scrub.addEventListener('change', sendScrub);

    $('btn-dir-start').addEventListener('click', () => post('director', { style: $('sel-style').value }));
    $('btn-dir-stop').addEventListener('click', () => post('directorStop'));
    const killChange = () => post('killcam', { on: $('chk-kill').checked, slowmo: $('chk-kill-slow').checked && !$('chk-kill-slow').disabled, seconds: 3.5 });
    $('chk-kill').addEventListener('change', killChange);
    $('chk-kill-slow').addEventListener('change', () => { if ($('chk-kill').checked) killChange(); });

    $('btn-bars').addEventListener('click', () => post('letterbox', { on: !(overlay && overlay.bars > 0.01) }));
    $('btn-fade-black').addEventListener('click', () => post('fade', { to: 'black', seconds: 1.2 }));
    $('btn-fade-clear').addEventListener('click', () => post('fade', { to: 'clear', seconds: 1.2 }));
    $('btn-slow').addEventListener('click', () => post('slowmo', { factor: 0.3, seconds: 2 }));
    $('btn-title').addEventListener('click', () => post('title', { text: $('in-ttext').value, sub: $('in-tsub').value, seconds: 4 }));

    $('btn-photo-on').addEventListener('click', () => post('photoEnter'));
    $('btn-photo-off').addEventListener('click', () => post('photoExit'));
    $('btn-shot').addEventListener('click', () => {
      const name = $('in-shot').value.trim();
      post('photoShot', NAME_RE.test(name) ? { name } : {});
    });

    // Клавиатура: пока в поле курсор, она нужна странице, а не игре (иначе в режиме HUD буквы уходят в игру).
    document.addEventListener('focusin', (e) => {
      if (e.target && e.target.matches && e.target.matches('input[type="text"], input[type="number"]')) {
        try { game.keyboard(true); } catch (err) { /* без моста */ }
      }
    });
    document.addEventListener('focusout', () => { try { game.keyboard(false); } catch (err) { /* без моста */ } });
  }

  // ───────────── вход для client.lua ─────────────
  window.cineStudio = {
    onState(s) { S = s || {}; localError = null; render(); },
    onOverlay,
    // для тестов и отладки
    _lang: () => lang,
  };

  function start() {
    buildLooks();
    wire();
    applyLang();
    onOverlay({ bars: 0, fade: 0 });
    // Рукопожатие: client.lua в ответ присылает полное состояние.
    const ask = () => { try { post('hello'); } catch (e) { /* игра ещё не дала мост */ } };
    if (window.game && window.game.api) ask();
    else {
      let n = 0;
      const timer = setInterval(() => { if ((window.game && window.game.api) || ++n > 50) { clearInterval(timer); ask(); } }, 100);
    }
  }

  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', start);
  else start();
})();
