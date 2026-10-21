// Проверки страницы Cine Studio без игры: studio.html + studio.js в jsdom. Запускает tools/cine_test/web_run.py.
//
//   node web_test.js        (jsdom берётся из NODE_PATH)
'use strict';
const fs = require('fs');
const path = require('path');
const { JSDOM, VirtualConsole } = require('jsdom');

const WEB = path.join(__dirname, '..', '..', 'builtin', 'cinestudio', 'web');
let pass = 0, fail = 0;
function check(title, cond, extra) {
  if (cond) pass++;
  else { fail++; console.log('FAIL ' + title + (extra !== undefined ? '  (' + extra + ')' : '')); }
}
const html = fs.readFileSync(path.join(WEB, 'studio.html'), 'utf8');
const js = fs.readFileSync(process.env.CINE_JS || path.join(WEB, 'studio.js'), 'utf8'); // CINE_JS — испорченная копия для проверки мутаций
const css = fs.readFileSync(path.join(WEB, 'studio.css'), 'utf8');

// ───────────── статические проверки исходников ─────────────
function staticChecks() {
  const code = js.replace(/\/\/.*$/gm, '').replace(/\/\*[\s\S]*?\*\//g, '');
  const bad = /\b(innerHTML|outerHTML|insertAdjacentHTML|document\.write|eval\s*\(|new\s+Function|setTimeout\s*\(\s*['"`]|\.srcdoc|createContextualFragment)\b/;
  const m = bad.exec(code);
  check('безопасный DOM: в studio.js нет ' + (m ? m[0] : 'опасных конструкций'), !m, m && m[0]);
  check('CSP: скрипты только с диска', /script-src file:;/.test(html) && !/script-src[^;]*unsafe-inline/.test(html));
  check('CSP: connect-src none', /connect-src 'none'/.test(html));
  check('в studio.html нет встроенных скриптов и обработчиков', !/<script(?![^>]*\bsrc=)/i.test(html) && !/\son\w+\s*=/i.test(html));
  check('страница прозрачная (HUD)', /html, body \{[^}]*background: transparent/.test(css));
  check('оверлей не ловит мышь', /#overlay \{[^}]*pointer-events: none/.test(css));

  // локализация: все ключи t('...') и data-i / data-ph есть в обоих языках, словари совпадают
  const sandbox = {};
  new Function('window', 'document', 'navigator', 'localStorage',
    js.slice(js.indexOf('const I18N'), js.indexOf('window.CINE_I18N')) + '; window.I18N = I18N;')(sandbox, null, {}, null);
  const I = sandbox.I18N;
  const keys = new Set();
  for (const mm of js.matchAll(/\bt\(\s*'([\w.]+)'/g)) if (!mm[1].endsWith('.')) keys.add(mm[1]);
  for (const mm of html.matchAll(/data-(?:i|ph)="([\w.]+)"/g)) keys.add(mm[1]);
  for (const mm of js.matchAll(/'(look\.\w+)'/g)) keys.add(mm[1]);
  for (const n of ['battle', 'follow', 'orbit']) keys.add('dir.' + n);
  for (const l of ['en', 'ru', 'uk']) {
    const missing = [...keys].filter((k) => !(k in I[l]));
    check('i18n: в «' + l + '» есть все ключи', missing.length === 0, missing.join(', '));
  }
  const extra = Object.keys(I.en).filter((k) => !(k in I.ru)).concat(Object.keys(I.ru).filter((k) => !(k in I.en)),
    Object.keys(I.en).filter((k) => !(k in I.uk)), Object.keys(I.uk).filter((k) => !(k in I.en)));
  check('i18n: словари совпадают по ключам', extra.length === 0, extra.join(', '));
  for (const k of Object.keys(I.en)) {
    const a = (I.en[k].match(/\{\w+\}/g) || []).sort().join(), b = (I.ru[k].match(/\{\w+\}/g) || []).sort().join();
    const c = ((I.uk[k] || '').match(/\{\w+\}/g) || []).sort().join();
    if (a !== b || a !== c) check('i18n: подстановки в «' + k + '» совпадают', false, a + ' vs ' + b + ' vs ' + c);
  }
  check('i18n: подстановки совпадают', true);
}

// ───────────── страница в jsdom ─────────────
async function open(lang) {
  const posts = [];
  const log = { closed: 0, keyboard: [] };
  const vc = new VirtualConsole();
  vc.on('jsdomError', (e) => { fail++; console.log('FAIL ошибка страницы: ' + (e.detail || e.message)); });
  const dom = new JSDOM(html.replace('<script src="studio.js"></script>', ''), {
    runScripts: 'outside-only', url: 'file:///C:/game/modloader/builtin/cinestudio/web/studio.html', virtualConsole: vc,
    beforeParse(w) {
      Object.defineProperty(w.navigator, 'language', { value: lang, configurable: true });
      w.game = {
        api: (name, ...args) => { posts.push({ name, args, msg: name === 'bridge.post' ? JSON.parse(args[1]) : null }); return Promise.resolve(true); },
        close: () => { log.closed++; return Promise.resolve('ok'); },
        keyboard: (on) => { log.keyboard.push(!!on); return Promise.resolve('ok'); },
      };
    },
  });
  dom.window.eval(js);
  const w = dom.window;
  if (w.document.readyState !== 'complete') await new Promise((r) => w.addEventListener('load', r));
  const d = w.document;
  const $ = (id) => d.getElementById(id);
  const cmds = () => posts.filter((p) => p.name === 'bridge.post').map((p) => p.msg);
  const last = () => cmds()[cmds().length - 1];
  const click = (id) => $(id).dispatchEvent(new w.MouseEvent('click', { bubbles: true }));
  const fire = (node, type) => node.dispatchEvent(new w.Event(type, { bubbles: true }));
  return { w, d, $, posts, cmds, last, click, fire, log, dom };
}

const STATE = () => ({
  mode: 'panel', inGame: true, net: 'offline', canSlowmo: true,
  play: { playing: false, paused: false, t: 0, speed: 1, loop: false, duration: 0 },
  path: { name: 'fly', duration: 9, keys: [
    { t: 0, x: 100, z: 100, yaw: 0.5, pitch: 0.9, dist: 140 },
    { t: 4, x: 220, z: 160, yaw: 1.4, pitch: 0.6, dist: 70 },
    { t: 9, x: 260, z: 260, yaw: 2.4, pitch: 0.45, dist: 45 } ] },
  saved: ['fly', 'intro'], director: { on: false }, killcam: false, photo: false, slowmo: false,
});

async function dynamicChecks() {
  const P = await open('ru-RU');
  check('старт: рукопожатие hello отправлено', P.cmds().some((c) => c.cmd === 'hello'));
  check('старт: команды идут в канал cinestudio', P.posts.every((p) => p.name !== 'bridge.post' || p.args[0] === 'cinestudio'));
  check('язык по системе: русский', P.w.cineStudio._lang() === 'ru');
  check('заголовок панели', P.$('h-title').textContent === 'Cine Studio');
  check('перевод применён к кнопкам', P.$('btn-addkey').textContent.includes('Ключ'));
  check('пустая панель: пути нет', P.$('path-info').textContent.includes('Пути нет'));

  // ── состояние
  P.w.cineStudio.onState(STATE());
  check('статус: в партии', P.$('status').textContent.includes('В партии') && P.$('status').textContent.includes('offline'));
  check('путь: сводка', P.$('path-info').textContent === 'fly: ключей 3, 9.0 с', P.$('path-info').textContent);
  check('ключи: три строки', P.d.querySelectorAll('#keys .key').length === 3);
  check('ключи: время в поле', P.d.querySelector('#keys .key input').value === '0');
  check('сохранённые: два пункта', P.$('sel-saved').options.length === 2);
  check('Играть доступна (2+ ключа, в партии)', !P.$('btn-play').disabled);
  check('Пауза/Стоп недоступны пока не играет', P.$('btn-pause').disabled && P.$('btn-stop').disabled);
  check('ползунок: максимум = длительность', Number(P.$('rng-scrub').max) === 9);
  check('панель видна', !P.$('panel').hidden);
  check('слоу-мо доступно в одиночной', !P.$('btn-slow').disabled && !P.$('chk-kill-slow').disabled);

  // пустые списки приходят из json.encode как {} — это не ломает страницу
  const empty = STATE(); empty.saved = {}; empty.path = { name: 'x', duration: 0, keys: {} };
  P.w.cineStudio.onState(empty);
  check('пустой {} вместо массива: ключей нет', P.d.querySelectorAll('#keys .key').length === 0);
  check('пустой {} вместо массива: заглушка «нет сохранённых»', P.$('sel-saved').options.length === 1 && P.$('sel-saved').value === '');
  check('Играть недоступна без ключей', P.$('btn-play').disabled);
  check('Загрузить недоступна без сохранённых', P.$('btn-load').disabled);
  P.w.cineStudio.onState(STATE());

  // не в партии
  const menu = STATE(); menu.inGame = false;
  P.w.cineStudio.onState(menu);
  check('вне партии: статус', P.$('status').textContent.includes('Не в партии'));
  check('вне партии: Играть и «+Ключ» недоступны', P.$('btn-play').disabled && P.$('btn-addkey').disabled);
  P.w.cineStudio.onState(STATE());

  // ── путь
  P.$('in-name').value = 'bad name!';
  P.click('btn-new');
  check('Новый: плохое имя — команды нет, ошибка видна', !P.cmds().some((c) => c.cmd === 'newPath') && !P.$('error').hidden);
  P.$('in-name').value = 'my_path-1';
  P.click('btn-new');
  check('Новый: команда newPath', P.last().cmd === 'newPath' && P.last().name === 'my_path-1');
  P.click('btn-load');
  check('Загрузить: loadPath с выбранным именем', P.last().cmd === 'loadPath' && P.last().name === 'fly');
  P.$('sel-saved').value = 'intro';
  P.fire(P.$('sel-saved'), 'change');
  check('смена выбора: selectPath', P.last().cmd === 'selectPath' && P.last().name === 'intro');
  P.click('btn-addkey');
  check('+Ключ: dt по умолчанию 3', P.last().cmd === 'addKey' && P.last().dt === 3);
  P.$('in-dt').value = '5.5';
  P.click('btn-addkey');
  check('+Ключ: dt из поля', P.last().dt === 5.5);
  P.click('btn-save');
  check('Сохранить', P.last().cmd === 'savePath');
  // удаление — два клика
  const before = P.cmds().length;
  P.click('btn-del');
  check('Удалить: первый клик только спрашивает', P.cmds().length === before && P.$('btn-del').textContent === 'Точно?');
  P.click('btn-del');
  check('Удалить: второй клик удаляет', P.last().cmd === 'deletePath' && P.last().name === 'intro');
  check('Удалить: кнопка возвращается', P.$('btn-del').textContent === 'Удалить');

  // ключи
  const rows = P.d.querySelectorAll('#keys .key');
  const btns = rows[1].querySelectorAll('button');
  btns[0].click();
  check('ключ: показать', P.last().cmd === 'goKey' && P.last().i === 2);
  btns[1].click();
  check('ключ: заменить камерой', P.last().cmd === 'updateKey' && P.last().i === 2);
  btns[2].click();
  check('ключ: удалить', P.last().cmd === 'delKey' && P.last().i === 2);
  const tin = rows[2].querySelector('input');
  tin.value = '12.5';
  P.fire(tin, 'change');
  check('ключ: новое время', P.last().cmd === 'setKeyTime' && P.last().i === 3 && P.last().t === 12.5);

  // ── воспроизведение
  P.$('sel-speed').value = '2';
  P.$('chk-loop').checked = true;
  P.$('chk-fade').checked = true;
  P.click('btn-play');
  const play = P.last();
  check('Играть: параметры', play.cmd === 'play' && play.speed === 2 && play.loop === true && play.letterbox === true && play.fade === true);
  const playing = STATE(); playing.play = { playing: true, paused: false, t: 3.5, speed: 2, loop: true, duration: 9, path: 'fly' };
  P.w.cineStudio.onState(playing);
  check('идёт: Пауза и Стоп доступны', !P.$('btn-pause').disabled && !P.$('btn-stop').disabled);
  check('идёт: ползунок следует за временем', Number(P.$('rng-scrub').value) === 3.5);
  check('идёт: подпись времени', P.$('lbl-time').textContent === '3.5 / 9.0', P.$('lbl-time').textContent);
  P.click('btn-pause');
  check('Пауза: on=true', P.last().cmd === 'pause' && P.last().on === true);
  playing.play.paused = true;
  P.w.cineStudio.onState(playing);
  check('на паузе кнопка «Дальше»', P.$('btn-pause').textContent === 'Дальше');
  P.click('btn-pause');
  check('Дальше: on=false', P.last().on === false);
  P.$('sel-speed').value = '0.5';
  P.fire(P.$('sel-speed'), 'change');
  check('смена скорости на ходу', P.last().cmd === 'speed' && P.last().v === 0.5);
  P.$('rng-scrub').value = '6';
  P.fire(P.$('rng-scrub'), 'input');
  check('ползунок во время игры: seek', P.last().cmd === 'seek' && P.last().t === 6);
  P.click('btn-stop');
  check('Стоп', P.last().cmd === 'stop');
  // ручка в руках: состояние не сбрасывает положение
  P.$('rng-scrub').dispatchEvent(new P.w.Event('pointerdown'));
  P.$('rng-scrub').value = '7';
  P.w.cineStudio.onState(playing);
  check('ползунок в руках: не перезаписывается состоянием', Number(P.$('rng-scrub').value) === 7);
  P.$('rng-scrub').dispatchEvent(new P.w.Event('pointerup'));
  P.w.cineStudio.onState(STATE());
  P.$('rng-scrub').value = '2';
  P.fire(P.$('rng-scrub'), 'change');
  check('ползунок без игры: previewAt', P.last().cmd === 'previewAt' && P.last().t === 2);

  // ── режиссёр и килкам
  P.$('sel-style').value = 'orbit';
  P.click('btn-dir-start');
  check('Режиссёр: старт со стилем', P.last().cmd === 'director' && P.last().style === 'orbit');
  const dir = STATE(); dir.director = { on: true, style: 'battle' };
  P.w.cineStudio.onState(dir);
  check('Режиссёр: подпись работает', P.$('dir-info').textContent === 'Работает: Бой', P.$('dir-info').textContent);
  check('Режиссёр: Стоп доступен', !P.$('btn-dir-stop').disabled);
  P.click('btn-dir-stop');
  check('Режиссёр: стоп', P.last().cmd === 'directorStop');
  P.$('chk-kill').checked = true;
  P.fire(P.$('chk-kill'), 'change');
  check('Килкам: включение без замедления', P.last().cmd === 'killcam' && P.last().on === true && P.last().slowmo === false);
  P.$('chk-kill-slow').checked = true;
  P.fire(P.$('chk-kill-slow'), 'change');
  check('Килкам: с замедлением', P.last().slowmo === true);
  const net = STATE(); net.canSlowmo = false; net.net = 'client';
  P.w.cineStudio.onState(net);
  check('по сети слоу-мо недоступно', P.$('btn-slow').disabled && P.$('chk-kill-slow').disabled);
  P.$('chk-kill').checked = true;
  P.fire(P.$('chk-kill'), 'change');
  check('по сети килкам идёт без замедления', P.last().slowmo === false);
  P.w.cineStudio.onState(STATE());

  // ── оверлей
  P.w.cineStudio.onOverlay({ bars: 0.11, fade: 0.5, fadeColor: 'black', hidden: false });
  check('оверлей: верхняя полоса 11vh', P.$('bar-top').style.height === '11vh', P.$('bar-top').style.height);
  check('оверлей: нижняя полоса 11vh', P.$('bar-bottom').style.height === '11vh');
  check('оверлей: затемнение', P.$('fade').style.opacity === '0.5');
  check('оверлей: кнопка полос подсвечена', P.$('btn-bars').classList.contains('on'));
  P.w.cineStudio.onOverlay({ bars: 0, fade: 1, fadeColor: 'white' });
  check('оверлей: белое затемнение', P.$('fade').style.background === 'rgb(255, 255, 255)' || P.$('fade').style.background === '#fff', P.$('fade').style.background);
  P.w.cineStudio.onOverlay({ bars: 9, fade: 7 });
  check('оверлей: значения ограничены (полосы ≤ 30vh, затемнение ≤ 1)', P.$('bar-top').style.height === '30vh' && P.$('fade').style.opacity === '1');
  P.w.cineStudio.onOverlay({ bars: 0, fade: 0, title: { text: 'Полтава', sub: '1709', alpha: 0.7 } });
  check('титр: текст и подпись', P.$('title-main').textContent === 'Полтава' && P.$('title-sub').textContent === '1709');
  check('титр: прозрачность', P.$('title').style.opacity === '0.7');
  P.w.cineStudio.onOverlay({ bars: 0, fade: 0 });
  check('титр убран', P.$('title').style.opacity === '0' && P.$('title-main').textContent === '');
  P.w.cineStudio.onOverlay({ bars: 0.11, fade: 0 });
  P.click('btn-bars');
  check('Полосы: при включённых — выключить', P.last().cmd === 'letterbox' && P.last().on === false);
  P.w.cineStudio.onOverlay({ bars: 0, fade: 0 });
  P.click('btn-bars');
  check('Полосы: при выключенных — включить', P.last().on === true);
  P.click('btn-fade-black');
  check('В чёрное', P.last().cmd === 'fade' && P.last().to === 'black');
  P.click('btn-fade-clear');
  check('Из чёрного', P.last().cmd === 'fade' && P.last().to === 'clear');
  P.click('btn-slow');
  check('Слоу-мо', P.last().cmd === 'slowmo' && P.last().factor === 0.3);
  P.$('in-ttext').value = 'Заголовок';
  P.$('in-tsub').value = 'подпись';
  P.click('btn-title');
  check('Титр: команда', P.last().cmd === 'title' && P.last().text === 'Заголовок' && P.last().sub === 'подпись');

  // оверлей скрывает панель (фоторежим) и режим «только оверлей»
  P.w.cineStudio.onOverlay({ bars: 0, fade: 0, hidden: true });
  check('hidden: панель спрятана', P.$('panel').hidden);
  P.w.cineStudio.onOverlay({ bars: 0, fade: 0, hidden: false });
  check('hidden=false: панель вернулась', !P.$('panel').hidden);
  const ov = STATE(); ov.mode = 'overlay';
  P.w.cineStudio.onState(ov);
  check('режим overlay: панели нет', P.$('panel').hidden);
  P.w.cineStudio.onState(STATE());
  check('режим panel: панель есть', !P.$('panel').hidden);

  // ── фоторежим
  check('фото: ползунки скрыты пока не в фоторежиме', P.$('looks').hidden);
  const photo = STATE(); photo.photo = true; photo.look = { saturation: 1.25, bloom: 0.2, contrast: 1 };
  P.w.cineStudio.onState(photo);
  check('фото: ползунки видны', !P.$('looks').hidden);
  check('фото: ползунок берёт значение из игры', Number(P.d.querySelector('#look-saturation input').value) === 1.25);
  check('фото: подпись значения', P.d.querySelector('#look-saturation .val').textContent === '1.25');
  check('фото: «Выйти» доступна, «Войти» нет', !P.$('btn-photo-off').disabled && P.$('btn-photo-on').disabled);
  const slider = P.d.querySelector('#look-bloom input');
  slider.value = '0.4';
  P.fire(slider, 'change');
  check('фото: ползунок шлёт photoLook', P.last().cmd === 'photoLook' && P.last().bloom === 0.4);
  P.$('in-shot').value = 'my-shot_1';
  P.click('btn-shot');
  check('фото: снимок с именем', P.last().cmd === 'photoShot' && P.last().name === 'my-shot_1');
  P.$('in-shot').value = '../evil';
  P.click('btn-shot');
  check('фото: плохое имя — без имени (назначит client.lua)', P.last().cmd === 'photoShot' && P.last().name === undefined);
  photo.lastShot = 'C:/game/modloader/data/shots/shot_001.bmp';
  P.w.cineStudio.onState(photo);
  check('фото: путь последнего снимка', P.$('shot-info').textContent.includes('shot_001.bmp'));
  P.click('btn-photo-off');
  check('фото: выход', P.last().cmd === 'photoExit');
  P.w.cineStudio.onState(STATE());
  P.click('btn-photo-on');
  check('фото: вход', P.last().cmd === 'photoEnter');

  // ── безопасность: данные из состояния — только текст
  const evil = STATE();
  evil.path.name = '<img src=x onerror=alert(1)>';
  evil.saved = ['<script>alert(1)</script>', '"><b>x</b>'];
  evil.error = '<svg onload=alert(1)>';
  evil.lastShot = '<img src=y>';
  evil.photo = true;
  P.w.cineStudio.onState(evil);
  check('безопасность: имя пути не стало разметкой', P.d.querySelectorAll('img, svg, script').length === 0 && P.$('path-info').children.length === 0 && P.$('error').children.length === 0 && P.$('shot-info').children.length === 0 && P.$('sel-saved').querySelectorAll('b, script').length === 0);
  check('безопасность: имя показано как текст', P.$('path-info').textContent.includes('<img src=x'));
  check('безопасность: ошибка показана как текст', P.$('error').textContent === '<svg onload=alert(1)>');
  check('безопасность: список сохранённых — текст', P.$('sel-saved').options[0].textContent === '<script>alert(1)</script>');
  P.w.cineStudio.onOverlay({ bars: 0, fade: 0, title: { text: '<b>bold</b>', sub: '<i>x</i>', alpha: 1 } });
  check('безопасность: титр — текст', P.d.querySelector('#title b') === null && P.$('title-main').textContent === '<b>bold</b>');
  P.w.cineStudio.onState(STATE());

  // ── ошибка от client.lua
  const err = STATE(); err.error = 'a path needs at least 2 points';
  P.w.cineStudio.onState(err);
  check('ошибка из client.lua видна', !P.$('error').hidden && P.$('error').textContent.includes('at least 2'));
  P.w.cineStudio.onState(STATE());
  check('ошибка снимается со следующим состоянием', P.$('error').hidden);

  // ── язык
  P.click('btn-lang');
  check('язык: русский → украинский', P.w.cineStudio._lang() === 'uk' && P.$('btn-addkey').textContent.includes('Ключ') && P.$('btn-lang').textContent === 'EN');
  check('язык: украинская сводка пути', P.$('path-info').textContent === 'fly: ключів 3, 9.0 с', P.$('path-info').textContent);
  P.click('btn-lang');
  check('язык: переключился на английский', P.w.cineStudio._lang() === 'en' && P.$('btn-addkey').textContent.includes('Key'));
  check('язык: плейсхолдеры', P.$('in-name').getAttribute('placeholder').startsWith('path name'));
  check('язык: сводка пути на английском', P.$('path-info').textContent === 'fly: 3 keys, 9.0 s', P.$('path-info').textContent);
  check('язык: ключи перерисованы', P.d.querySelectorAll('#keys .key').length === 3);
  P.click('btn-lang');
  check('язык: обратно на русский', P.w.cineStudio._lang() === 'ru');

  // ── клавиатура и закрытие
  P.log.keyboard.length = 0;
  P.$('in-name').dispatchEvent(new P.w.Event('focusin', { bubbles: true }));
  check('поле в фокусе: страница берёт клавиатуру', P.log.keyboard[0] === true);
  P.$('in-name').dispatchEvent(new P.w.Event('focusout', { bubbles: true }));
  check('фокус ушёл: клавиатура возвращена игре', P.log.keyboard[1] === false);
  P.click('btn-close');
  check('Закрыть: game.close()', P.log.closed === 1);

  // английская система по умолчанию
  const E = await open('en-US');
  check('язык по системе: английский', E.w.cineStudio._lang() === 'en');
  E.w.close();
  const U = await open('uk-UA');
  check('язык по системе: украинский', U.w.cineStudio._lang() === 'uk' && U.$('btn-lang').textContent === 'EN');
  U.w.close();
  P.w.close();
}

staticChecks();
dynamicChecks().catch((e) => { fail++; console.log('FAIL исключение в проверках: ' + (e && e.stack || e)); }).then(() => {
  console.log('cine web: ' + pass + ' passed, ' + fail + ' failed');
  process.exit(fail ? 1 : 0);
});
