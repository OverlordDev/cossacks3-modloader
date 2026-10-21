'use strict';
// Безопасный показ README. Текст из интернета НЕ становится разметкой: никакого innerHTML, сырой HTML из README
// выводится как обычный текст, ссылки не открываются (страница с мостом к игре не должна никуда уходить), а
// картинки берутся только с GitHub. Узлы строятся createElement/textContent.
(function () {
  const IMG_OK = /^https:\/\/(raw\.githubusercontent\.com|[a-z0-9-]+\.githubusercontent\.com|github\.com)\//i;

  function el(tag, cls, text) {
    const e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text != null) e.textContent = text;
    return e;
  }

  // Встроенная разметка: `код`, ![картинка](url), [текст](url), **жирный**, *курсив*, голые https-адреса.
  const INLINE_SRC = /(`[^`\n]+`)|(!\[([^\]\n]*)\]\(([^)\s]+)(?:\s+"[^"]*")?\))|(\[([^\]\n]+)\]\(([^)\s]+)(?:\s+"[^"]*")?\))|(\*\*([^*\n]+)\*\*)|(__([^_\n]+)__)|(\*([^*\n]+)\*)|(\b_([^_\n]+)_\b)|(https?:\/\/[^\s<>)\]]+)/g.source;

  function inline(text, ctx) {
    const out = document.createDocumentFragment();
    let last = 0;
    // Своя копия регулярки на каждый вызов: inline() вызывает сама себя (текст ссылки, жирный), и общий
    // lastIndex зацикливал разбор.
    const re = new RegExp(INLINE_SRC, 'g');
    let m;
    while ((m = re.exec(text)) !== null) {
      if (m.index > last) out.append(document.createTextNode(text.slice(last, m.index)));
      last = re.lastIndex;
      if (m[1]) {
        out.append(el('code', null, m[1].slice(1, -1)));
      } else if (m[2]) {
        out.append(image(m[3], m[4], ctx));
      } else if (m[5]) {
        out.append(link(inline(m[6], ctx), m[7], ctx));
      } else if (m[8] || m[10]) {
        const b = el('b');
        b.append(inline(m[9] || m[11], ctx));
        out.append(b);
      } else if (m[12] || m[14]) {
        const i = el('i');
        i.append(inline(m[13] || m[15], ctx));
        out.append(i);
      } else if (m[16]) {
        out.append(link(document.createTextNode(m[16]), m[16], ctx));
      }
    }
    if (last < text.length) out.append(document.createTextNode(text.slice(last)));
    return out;
  }

  function link(content, url, ctx) {
    const s = el('span', 'lnk');
    s.title = url;
    s.append(content);
    s.addEventListener('click', (e) => { e.preventDefault(); if (ctx.onLink) ctx.onLink(absolute(url, ctx)); });
    return s;
  }

  function absolute(url, ctx) {
    if (/^https?:\/\//i.test(url)) return url;
    if (url.startsWith('#') || /^[a-z][a-z0-9+.-]*:/i.test(url)) return url; // mailto: и т.п. — только текстом
    if (ctx.rawBase) return ctx.rawBase + url.replace(/^\.?\//, '');
    return url;
  }

  function image(alt, url, ctx) {
    const full = absolute(url, ctx);
    if (!IMG_OK.test(full) || ctx.images >= 8) {
      return document.createTextNode(alt ? '[' + alt + ']' : '[image]');
    }
    ctx.images++;
    const img = document.createElement('img');
    img.alt = alt;
    img.loading = 'lazy';
    img.referrerPolicy = 'no-referrer';
    img.src = full;
    img.addEventListener('error', () => img.replaceWith(document.createTextNode(alt ? '[' + alt + ']' : '[image]')));
    return img;
  }

  function render(text, opts) {
    const ctx = { onLink: opts && opts.onLink, rawBase: opts && opts.rawBase, images: 0 };
    const root = document.createDocumentFragment();
    const lines = String(text || '').replace(/\r\n?/g, '\n').split('\n');
    let i = 0;
    const para = [];
    const flush = () => {
      if (!para.length) return;
      const p = el('p');
      p.append(inline(para.join(' '), ctx));
      root.append(p);
      para.length = 0;
    };
    while (i < lines.length) {
      const line = lines[i];
      let m;
      if ((m = /^\s*(```|~~~)/.exec(line))) {                       // блок кода
        flush();
        const fence = m[1];
        const code = [];
        i++;
        while (i < lines.length && !lines[i].trim().startsWith(fence)) code.push(lines[i++]);
        i++;
        const pre = el('pre');
        pre.append(el('code', null, code.join('\n')));
        root.append(pre);
        continue;
      }
      if ((m = /^(#{1,6})\s+(.*?)\s*#*\s*$/.exec(line))) {          // заголовок
        flush();
        const h = el('h' + Math.min(4, m[1].length));
        h.append(inline(m[2], ctx));
        root.append(h);
        i++;
        continue;
      }
      if (/^\s*([-*_])(\s*\1){2,}\s*$/.test(line)) {                // линия
        flush();
        root.append(el('hr'));
        i++;
        continue;
      }
      if (/^\s*>/.test(line)) {                                     // цитата
        flush();
        const q = [];
        while (i < lines.length && /^\s*>/.test(lines[i])) q.push(lines[i++].replace(/^\s*>\s?/, ''));
        const bq = el('blockquote');
        bq.append(render(q.join('\n'), opts));
        root.append(bq);
        continue;
      }
      if (/^\s*([-*+]|\d+[.)])\s+/.test(line)) {                    // список
        flush();
        const ordered = /^\s*\d/.test(line);
        const list = el(ordered ? 'ol' : 'ul');
        while (i < lines.length && /^\s*([-*+]|\d+[.)])\s+/.test(lines[i])) {
          const li = el('li');
          li.append(inline(lines[i].replace(/^\s*([-*+]|\d+[.)])\s+/, ''), ctx));
          list.append(li);
          i++;
        }
        root.append(list);
        continue;
      }
      if (!line.trim()) { flush(); i++; continue; }
      para.push(line.trim());
      i++;
    }
    flush();
    return root;
  }

  window.renderMarkdown = render;
})();
