import re, subprocess, sys, os, json
root = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..'))
src = open(os.path.join(root, 'Modloader For Cossacks 3', 'core', 'WebUi.cpp'), encoding='utf-8').read()
js = src[src.index('R"js(') + 5: src.index(')js";')]
test = r'''
const sent = [];
const window = { cefQuery: (o) => { sent.push(o.request); setTimeout(() => o.onSuccess(window.__answer || 'null'), 0); } };
globalThis.window = window;
''' + js + r'''
(async () => {
  const out = [];
  window.__answer = '{"sum":5}';
  const r = await window.game.rpc('t.add', { x: 2, y: 3 });
  out.push(['rpc result', r.sum === 5]);
  const last = sent[sent.length - 1];
  out.push(['rpc wire', last.startsWith('rpc ') && JSON.parse(last.slice(4)).m === 't.add' && JSON.parse(last.slice(4)).a.x === 2]);
  await window.game.emit('t.click', undefined);
  const e = JSON.parse(sent[sent.length - 1].slice(5));
  out.push(['emit wire', sent[sent.length - 1].startsWith('emit ') && e.m === 't.click' && e.a === null]);
  // api идёт JSON-ом, не кодом
  window.__answer = '[1,2]';
  const a = await window.game.api('camera.pos', 1, 'x]]y', { k: [1] });
  const w = JSON.parse(sent[sent.length - 1].slice(4));
  out.push(['api wire', sent[sent.length - 1].startsWith('api ') && w.n === 'camera.pos' && w.a[1] === 'x]]y' && w.a[2].k[0] === 1 && a.length === 2]);
  // события Lua -> страница
  let got = null, got2 = null;
  window.game.on('t.update', (d) => { got = d; });
  window.game.on('t.update', () => { throw new Error('listener broke'); });
  window.game.on('t.update', (d) => { got2 = d; });
  window.game._rpc({ t: 'event', n: 't.update', d: { gold: 10 } });
  out.push(['event delivered', got && got.gold === 10]);
  out.push(['event: падающий подписчик не мешает следующим', got2 && got2.gold === 10]);
  // вызов метода страницы, ответ уходит rpcreply
  window.game.expose('t.page', async (args) => ({ echo: args.v }));
  window.game._rpc({ t: 'call', n: 't.page', d: { v: 7 }, id: '9' });
  await new Promise((r) => setTimeout(r, 20));
  const reply = sent.filter((s) => s.startsWith('rpcreply '))[0];
  const rb = reply && JSON.parse(reply.slice(9));
  out.push(['call reply ok', rb && rb.id === '9' && rb.ok === true && rb.v.echo === 7]);
  window.game._rpc({ t: 'call', n: 't.missing', d: null, id: '10' });
  await new Promise((r) => setTimeout(r, 20));
  const reply2 = sent.filter((s) => s.startsWith('rpcreply ')).pop();
  const rb2 = JSON.parse(reply2.slice(9));
  out.push(['call reply error', rb2.id === '10' && rb2.ok === false && /no such page method/.test(rb2.e)]);
  window.game.off('t.update');
  got = null; window.game._rpc({ t: 'event', n: 't.update', d: { gold: 1 } });
  out.push(['off', got === null]);
  let bad = out.filter((x) => !x[1]);
  for (const [n, ok] of out) console.log((ok ? 'ok   ' : 'FAIL ') + n);
  process.exit(bad.length ? 1 : 0);
})();
'''
r = subprocess.run(['node', '-e', test], capture_output=True, text=True, encoding='utf-8')
print(r.stdout + r.stderr)
sys.exit(r.returncode)
