'use strict';
// Подставной мост для проверки страницы в обычном браузере: hub.html?mock. В игре не используется.
// Повторяет форму ответов core/Hub.cpp (методы, поля, коды ошибок), но данные придуманы.
(function () {
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
  // Сценарии (адрес hub.html?mock&...): offline — GitHub недоступен, каталог из сохранённой копии; nocache — и копии нет;
  // rate=0 — исчерпан лимит API; problems=1 / problems=off — конфликты среди установленного. Тест меняет __mockNet.online.
  const Q = new URLSearchParams(location.search);
  window.__mockNet = { online: !Q.has('offline') && !Q.has('nocache'), failedOnce: false };
  const OFFLINE_NOTE = 'index: could not connect to raw.githubusercontent.com; search: search: could not connect to api.github.com';
  const jobs = new Map();
  let nextJob = 1;
  const config = { index: 'OverlordDev/cossacks3-modhub-index', topic: 'cossacks3-mod', language: '', hasToken: false,
                   indexIsPlaceholder: true, modloaderVersion: '0.2.0', rateLimit: { remaining: 52 }, restartPending: false,
                   note: 'index repository not found (OverlordDev/cossacks3-modhub-index) - the placeholder is not set up yet',
                   inGame: false, gameVersion: '2.2.3' };
  if (Q.has('offline') || Q.has('nocache')) { config.indexIsPlaceholder = false; config.index = 'owner/index'; }
  if (Q.get('rate') === '0') { config.rateLimit = { remaining: 0 }; config.indexIsPlaceholder = false; config.note = ''; }

  const MODS = [
    { id: 'living_battlefield', name: 'Living Battlefield', repo: 'illia/living-battlefield', author: 'Illia', trust: 'verified', stars: 128,
      description: 'Adaptive music, artillery echo and combat sounds — synthesized, no sound files at all.', tags: ['audio', 'demo'],
      versions: [{ version: '1.2.0', sha256: 'a'.repeat(64), size: 48213 }], requires: [], updated: '2026-09-30T10:00:00Z' },
    { id: 'iron_frontier', name: 'Iron Frontier', repo: 'illia/iron-frontier', author: 'Illia', trust: 'verified', stars: 342,
      description: 'Napoleonic era overhaul: artillery doctrine, morale, command chain and supply.', tags: ['gameplay', 'overhaul'],
      versions: [{ version: '0.9.1', sha256: 'b'.repeat(64), size: 912344 }], requires: ['living_battlefield'], updated: '2026-10-01T10:00:00Z' },
    { id: 'steel_musketeers', name: 'Steel Musketeers', repo: 'kozak/steel-musketeers', author: 'kozak', trust: 'verified', stars: 57,
      description: 'Fewer, stronger musketeers. A balance experiment in the spirit of AoE3 DE.', tags: ['balance', 'units'],
      versions: [{ version: '2.0.0', sha256: 'c'.repeat(64), size: 22000 }], requires: [], updated: '2026-08-12T10:00:00Z' },
    { id: 'night_sky', name: 'Night Sky', repo: 'somebody/night-sky', author: 'somebody', trust: 'community', stars: 19,
      description: 'Cinematic post-processing profiles: night, dusk, winter fog.', tags: ['graphics'], versions: [], requires: [], updated: '2026-09-02T10:00:00Z' },
    { id: 'new_nations_pack', name: 'New Nations Pack', repo: 'devs/new-nations-pack', author: 'devs', trust: 'community', stars: 211,
      description: 'Adds Zaporozhian Sich, Mongols and Hetmanate as playable nations with their own units.', tags: ['nations', 'content'],
      versions: [], requires: [], updated: '2026-09-25T10:00:00Z' },
    { id: 'hud_plus', name: 'HUD Plus', repo: 'x/hud-plus', author: 'x', trust: 'community', stars: 8,
      description: 'A compact HUD with minimap tools. (needs a newer modloader)', tags: ['ui'], versions: [{ version: '1.0.0', modloader: '>=9.0' }],
      requires: [], updated: '2026-06-02T10:00:00Z', compat: { ok: false, reason: 'no version for modloader 0.2.0' } },
  ];
  const INSTALLED = [
    { id: 'devtools', name: 'Инспектор', version: '0.1.0', author: 'Illia', description: 'Живой осмотр игры', enabled: true, builtin: true, source: 'builtin' },
    { id: 'modhub', name: 'ModHub', version: '1.0.0', author: 'modloader', description: 'Лаунчер модов', enabled: true, builtin: true, source: 'builtin' },
    { id: 'steel_musketeers', name: 'Steel Musketeers', version: '1.5.0', author: 'kozak', description: 'Fewer, stronger musketeers.', enabled: true, builtin: false,
      source: 'verified', repo: 'kozak/steel-musketeers', pinned: false, updateAvailable: true, latest: '2.0.0', hasBackup: true },
    { id: 'my_wip_mod', name: 'My WIP mod', version: '0.0.1', author: 'me', description: 'Work in progress', enabled: false, builtin: false, source: 'local' },
  ];

  if (Q.get('problems') === '1') {
    // iron_frontier требует living_battlefield (его нет); сломанный манифест; мод под другую версию модлоадера
    INSTALLED.push({ id: 'iron_frontier', name: 'Iron Frontier', version: '0.9.1', author: 'Illia', description: 'Napoleonic overhaul', enabled: true, builtin: false, source: 'verified', repo: 'illia/iron-frontier', pinned: false },
                   { id: 'broken_mod', folder: 'broken_mod', name: 'broken_mod', version: '', description: '', enabled: false, builtin: false, source: 'local', error: 'manifest.lua:3: unexpected symbol near \'}\'' },
                   { id: 'hud_plus', name: 'HUD Plus', version: '1.0.0', author: 'x', description: 'Compact HUD', enabled: true, builtin: false, source: 'community', repo: 'x/hud-plus', pinned: false });
  }
  if (Q.get('problems') === 'off') {
    INSTALLED.push({ id: 'iron_frontier', name: 'Iron Frontier', version: '0.9.1', author: 'Illia', description: 'Napoleonic overhaul', enabled: true, builtin: false, source: 'verified', repo: 'illia/iron-frontier', pinned: false },
                   { id: 'living_battlefield', name: 'Living Battlefield', version: '1.2.0', author: 'Illia', description: 'Adaptive music', enabled: false, builtin: false, source: 'verified', repo: 'illia/living-battlefield', pinned: false });
  }

  const README = [
    '# Living Battlefield', '', 'Adaptive **music** and *sound* for Cossacks 3 — **no sound files**, everything is synthesized.', '',
    '![preview](https://raw.githubusercontent.com/illia/living-battlefield/main/preview.png)', '',
    '## Features', '', '- Music layers follow the intensity of battle', '- Artillery echo in the valley', '- `audio.emitAt(...)` API', '',
    '```lua', 'audio.music.auto(true)', '```', '',
    '> Note: this is a demo mod.', '',
    'See [the docs](https://github.com/illia/living-battlefield/wiki) or https://github.com/illia/living-battlefield for details.', '',
    'Safety test: <img src=x onerror="alert(1)"> and <script>alert("xss")</script> must stay plain text, and',
    '[javascript link](javascript:alert(1)) must not navigate anywhere.',
  ].join('\n');

  function newJob(kind, run) {
    const job = { id: nextJob++, kind, state: 'running', stage: '', progress: 0, cancel: false };
    jobs.set(job.id, job);
    (async () => {
      try { job.result = await run(job); job.state = 'done'; job.progress = 1; }
      catch (e) { job.state = e.code === 'CANCELLED' ? 'cancelled' : 'error'; job.error = { code: e.code || 'INTERNAL', message: e.message || '' }; }
    })();
    return job;
  }
  const stage = async (job, name, p, ms) => {
    job.stage = name; job.progress = p;
    for (let i = 0; i < ms / 50; i++) { if (job.cancel) { const e = new Error('cancelled'); e.code = 'CANCELLED'; throw e; } await sleep(50); }
  };
  const fail = (code, message) => { const e = new Error(message); e.code = code; return e; };

  const prepared = new Map();
  function report(m, repo) {
    const bad = (repo || '').includes('bad_exe');
    const needsDep = (m && m.requires || []).filter((d) => !INSTALLED.some((i) => i.id === d));
    return { id: m ? m.id : 'manual_mod', name: m ? m.name : 'Manual Mod', version: m && m.versions[0] ? m.versions[0].version : '0.5.0', author: m ? m.author : 'someone',
      description: m ? m.description : '', multiplayer: 'optional', requires: m ? m.requires : [], files: 14, size: 482113, downloadSize: 48213,
      sides: m && m.id === 'iron_frontier' ? ['client', 'shared'] : ['client'], assets: m && m.id === 'steel_musketeers', patches: false, content: false, web: true,
      needsRestart: m && m.id === 'steel_musketeers',
      flags: m && m.id === 'iron_frontier' ? ['rules', 'network', 'pascal'] : ['network'], declared: {}, warnings: m && m.trust !== 'verified' ? ['this mod was not reviewed by anyone'] : [],
      trust: m ? m.trust : 'manual', repo: m ? m.repo : repo, tag: 'v1.0.0', sha256: 'd'.repeat(64), kind: 'asset', compat: m && m.compat ? m.compat : { ok: true },
      missingRequires: needsDep, existing: INSTALLED.some((i) => i.id === (m ? m.id : '')), existingManaged: true,
      existingVersion: (INSTALLED.find((i) => i.id === (m ? m.id : '')) || {}).version };
  }

  // ── профили и порядок загрузки (повторяют ответы core/Hub.cpp: order, setOrder, resetOrder, profile*) ──
  const DEPS = { iron_frontier: ['living_battlefield'] };
  const profiles = {};
  let activeProfile = '';
  let userOrder = null;                          // порядок, выбранный игроком (id модов из mods/)
  const profileFiles = [];
  const enabledMods = () => INSTALLED.filter((m) => !m.builtin && !m.error && m.enabled).map((m) => m.id);
  function orderRows() {
    const rows = INSTALLED.filter((m) => !m.error || m.builtin).map((m) => ({ ...m }));
    const base = rows.filter((m) => m.builtin).concat(rows.filter((m) => !m.builtin));
    const prio = (m) => (m.builtin ? 0 : userOrder && userOrder.includes(m.id) ? (userOrder.indexOf(m.id) + 1) * 10 : 0);
    const sorted = base.map((m, i) => ({ m, i })).sort((a, b) => prio(a.m) - prio(b.m) || a.i - b.i).map((x) => x.m);
    const out = [], seen = new Set();
    const visit = (m) => {
      if (seen.has(m.id)) return;
      seen.add(m.id);
      for (const d of DEPS[m.id] || []) { const dm = sorted.find((x) => x.id === d); if (dm) visit(dm); }
      out.push(m);
    };
    sorted.forEach(visit);
    return out.map((m) => ({ m, p: prio(m) }));
  }
  function orderResult() {
    let index = 0;
    const mods = orderRows().map(({ m, p }) => {
      const depsOk = (DEPS[m.id] || []).every((d) => INSTALLED.some((x) => x.id === d && x.enabled));
      const loaded = !!m.enabled && depsOk;
      return { id: m.id, name: m.name, folder: m.id, version: m.version, builtin: !!m.builtin, enabled: !!m.enabled, loaded, index: loaded ? index++ : -1,
               priority: p, basePriority: 0, overridden: !m.builtin && p !== 0, requires: DEPS[m.id] || [], error: depsOk ? undefined : 'requires a missing mod' };
    });
    return { mods, hasOverrides: !!(userOrder && userOrder.length) };
  }
  function profileList() {
    return { profiles: Object.entries(profiles).map(([name, p]) => ({ name, mods: p.mods, count: p.mods.length, hasOrder: !!p.order, created: p.created, updated: p.updated,
      missing: p.mods.filter((id) => !INSTALLED.some((m) => m.id === id)) })), active: activeProfile };
  }
  const badName = (n) => !String(n || '').trim();

  const api = {
    order: () => orderResult(),
    setOrder: (a) => { userOrder = (a.ids || []).slice(); return { ok: true, changed: true, needsRestart: false, order: orderResult() }; },
    resetOrder: () => { userOrder = null; return { ok: true, changed: true, needsRestart: false, order: orderResult() }; },
    profiles: () => profileList(),
    profileFiles: () => ({ files: profileFiles.slice(), dir: 'modloader/hub/profiles' }),
    profileSave: (a) => {
      if (badName(a.name)) return { error: { code: 'BAD_SPEC', message: 'the profile needs a name' } };
      const name = a.name.trim();
      profiles[name] = { mods: enabledMods(), order: userOrder ? userOrder.slice() : undefined, created: '2026-10-08T21:00:00Z', updated: '2026-10-08T21:00:00Z' };
      activeProfile = name;
      return { ...profileList(), ok: true, name };
    },
    profileApply: (a) => {
      const p = profiles[a.name];
      if (!p) return { error: { code: 'NOT_FOUND', message: 'no such profile' } };
      if (window.__mockNet.inGame) return { error: { code: 'IN_GAME', message: 'profiles can be switched only from the main menu' } };
      const enabled = [], disabled = [], missing = p.mods.filter((id) => !INSTALLED.some((m) => m.id === id));
      let files = false;
      for (const m of INSTALLED) {
        if (m.builtin || m.error) continue;
        const on = p.mods.includes(m.id);
        if (on !== !!m.enabled) { m.enabled = on; (on ? enabled : disabled).push(m.id); files = files || m.id === 'steel_musketeers'; }
      }
      userOrder = p.order ? p.order.slice() : null;
      const warnings = [];
      for (const id of p.mods) for (const d of DEPS[id] || []) if (!p.mods.includes(d)) warnings.push({ id, requires: d });
      activeProfile = a.name;
      if (files) config.restartPending = true;
      return { ok: true, name: a.name, changed: true, enabled, disabled, missing, warnings, needsRestart: files };
    },
    profileDelete: (a) => { delete profiles[a.name]; if (activeProfile === a.name) activeProfile = ''; return { ...profileList(), ok: true }; },
    profileRename: (a) => {
      if (badName(a.newName)) return { error: { code: 'BAD_SPEC', message: 'the profile needs a name' } };
      if (!profiles[a.name]) return { error: { code: 'NOT_FOUND', message: 'no such profile' } };
      if (a.newName !== a.name && profiles[a.newName]) return { error: { code: 'CONFLICT', message: 'a profile with this name already exists' } };
      profiles[a.newName] = profiles[a.name];
      if (a.newName !== a.name) delete profiles[a.name];
      if (activeProfile === a.name) activeProfile = a.newName;
      return { ...profileList(), ok: true };
    },
    profileExport: (a) => {
      const p = profiles[a.name];
      if (!p) return { error: { code: 'NOT_FOUND', message: 'no such profile' } };
      const text = JSON.stringify({ format: 'c3-modhub-profile', version: 1, name: a.name, mods: p.mods, order: p.order }, null, 2);
      const file = 'modloader/hub/profiles/' + a.name.replace(/[^A-Za-z0-9_-]/g, '_') + '.c3profile.json';
      profileFiles.push(file.split('/').pop());
      return { ok: true, file, dir: 'modloader/hub/profiles', text };
    },
    profileImport: (a) => {
      let doc;
      try { doc = JSON.parse(a.text || '{}'); } catch (e) { doc = null; }
      if (!doc || doc.format !== 'c3-modhub-profile' || !Array.isArray(doc.mods)) return { error: { code: 'BAD_SPEC', message: 'this is not a ModHub profile' } };
      let name = (a.name || doc.name || 'Imported').trim() || 'Imported';
      for (let i = 2; profiles[name]; i++) name = (doc.name || 'Imported') + ' (' + i + ')';
      const mods = doc.mods.filter((x) => typeof x === 'string' && /^\w+$/.test(x));
      profiles[name] = { mods, order: doc.order, created: '2026-10-08T21:00:00Z', updated: '2026-10-08T21:00:00Z' };
      return { ...profileList(), ok: true, name, skipped: doc.mods.length - mods.length, missing: mods.filter((id) => !INSTALLED.some((m) => m.id === id)) };
    },
    config: () => {
      if (Q.has('offline') || Q.has('nocache')) config.note = window.__mockNet.online ? '' : OFFLINE_NOTE;
      return { ...config };
    },
    setConfig: (a) => { Object.assign(config, a.token != null ? { hasToken: !!a.token } : {}, { index: a.index ?? config.index, topic: a.topic ?? config.topic, language: a.language ?? config.language });
                       config.indexIsPlaceholder = config.index === 'OverlordDev/cossacks3-modhub-index'; return { ok: true }; },
    refresh: () => ({ job: newJob('refresh', async (j) => { await stage(j, 'index', 0.1, 400); await stage(j, 'search', 0.5, 400); await stage(j, 'updates', 0.8, 300); return { count: MODS.length }; }).id }),
    catalog: (a) => {
      let list = (Q.has('nocache') && !window.__mockNet.online ? [] : MODS).map((m) => { const inst = INSTALLED.find((i) => i.id === m.id);
        return { ...m, compat: m.compat || { ok: true, reason: '' }, installed: !!inst, installedVersion: inst && inst.version, enabled: inst && inst.enabled,
                 latest: m.versions[0] && m.versions[0].version, updateAvailable: !!(inst && inst.updateAvailable) }; });
      const q = (a.query || '').toLowerCase();
      if (q) list = list.filter((m) => (m.name + m.description + m.repo + m.author + m.tags.join(' ')).toLowerCase().includes(q));
      if (a.trust) list = list.filter((m) => m.trust === a.trust);
      if (a.tag) list = list.filter((m) => m.tags.includes(a.tag));
      if (a.sort === 'name') list.sort((x, y) => x.name.localeCompare(y.name)); else list.sort((x, y) => (y.trust === 'verified') - (x.trust === 'verified') || y.stars - x.stars);
      return { mods: list, note: '' };
    },
    installed: () => ({ mods: INSTALLED.map((m) => ({ ...m })) }),
    details: (a) => ({ job: newJob('details', async (j) => { await stage(j, 'readme', 0.4, 500); await stage(j, 'releases', 0.8, 300);
      return { repo: a.repo, readme: README, releases: [{ tag: 'v1.2.0', name: 'Adaptive layers', published: '2026-09-30T10:00:00Z', body: 'Added stems and combat meter.\nFixed ducking.', prerelease: false },
                                                       { tag: 'v1.1.0', name: 'Echo', published: '2026-09-12T10:00:00Z', body: 'Artillery echo.', prerelease: false }] }; }).id }),
    prepare: (a) => ({ job: newJob('prepare', async (j) => {
      const m = MODS.find((x) => x.id === a.id) || MODS.find((x) => x.repo === (a.repo || '').split('@')[0]);
      if ((a.repo || '').includes('nope')) throw fail('NOT_FOUND', 'release of ' + a.repo + ': not found (404)');
      if ((a.repo || '').includes('neterr') && !window.__mockNet.failedOnce) { window.__mockNet.failedOnce = true; throw fail('NET', 'release of ' + a.repo + ': could not connect to api.github.com'); }
      if ((a.repo || '').includes('bad_exe')) throw fail('UNSAFE_ARCHIVE', "executable files are not allowed in a mod ('tools/helper.exe')");
      await stage(j, 'release', 0.08, 300); await stage(j, 'download', 0.3, 900); await stage(j, 'verify', 0.7, 300);
      await stage(j, 'extract', 0.8, 300); await stage(j, 'validate', 0.9, 300);
      const rep = report(m, a.repo);
      const token = 'tok' + j.id; prepared.set(token, { rep, m });
      return { token, report: rep }; }).id }),
    commit: (a) => ({ job: newJob('commit', async (j) => {
      const p = prepared.get(a.token); if (!p) throw fail('NOT_PREPARED', 'expired');
      if (p.rep.missingRequires.length) throw fail('MISSING_DEPS', 'required mods are not installed');
      await stage(j, 'install', 0.96, 500);
      const m = p.m; const old = INSTALLED.findIndex((i) => i.id === p.rep.id);
      const entry = { id: p.rep.id, name: p.rep.name, version: p.rep.version, author: p.rep.author, description: p.rep.description, enabled: true, builtin: false,
                      source: p.rep.trust, repo: p.rep.repo, pinned: false, hasBackup: old >= 0 };
      if (old >= 0) INSTALLED[old] = entry; else INSTALLED.push(entry);
      prepared.delete(a.token); config.restartPending = config.restartPending || !!p.rep.needsRestart;
      return { id: p.rep.id, version: p.rep.version, needsRestart: !!p.rep.needsRestart }; }).id }),
    discard: (a) => { prepared.delete(a.token); return { ok: true }; },
    remove: (a) => { const i = INSTALLED.findIndex((m) => m.id === a.id); if (i < 0) return { error: { code: 'NOT_FOUND', message: 'x' } }; INSTALLED.splice(i, 1); return { ok: true }; },
    rollback: (a) => { const m = INSTALLED.find((x) => x.id === a.id); if (m) { m.version = '1.0.0'; m.updateAvailable = true; m.hasBackup = false; } return { ok: true, version: '1.0.0' }; },
    pin: (a) => { const m = INSTALLED.find((x) => x.id === a.id); if (m) m.pinned = !!a.pinned; return { ok: true }; },
    setEnabled: (a) => { const m = INSTALLED.find((x) => x.id === a.id); if (m) m.enabled = !!a.enabled; return { ok: true }; },
    job: (a) => { const j = jobs.get(a.id); if (!j) return { error: { code: 'NOT_FOUND', message: 'no job' } };
      return { id: j.id, kind: j.kind, state: j.state, stage: j.stage, progress: j.progress, result: j.state === 'done' ? j.result : undefined, error: j.error }; },
    cancel: (a) => { const j = jobs.get(a.id); if (j) j.cancel = true; return { ok: true }; },
    parse: (a) => { const m = /^(?:https?:\/\/github\.com\/)?([\w.-]+\/[\w.-]+?)(?:\.git)?(?:@([\w.\/-]+))?$/.exec(a.text.trim());
                    return m ? { repo: m[1], ref: m[2] || '' } : { error: { code: 'BAD_SPEC', message: 'bad' } }; },
  };

  window.game = {
    async api(name, ...args) {
      await sleep(30);
      const m = /^hub\.(\w+)$/.exec(name);
      if (!m || !api[m[1]]) throw new Error('mock: no ' + name);
      return JSON.parse(JSON.stringify(api[m[1]](args[0] || {})));
    },
    close() { document.body.style.opacity = '0.25'; setTimeout(() => (document.body.style.opacity = ''), 600); },
    keyboard() {},
  };
})();
