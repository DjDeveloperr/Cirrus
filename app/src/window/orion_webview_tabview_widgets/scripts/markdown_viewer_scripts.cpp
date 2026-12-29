#include "markdown_viewer_scripts.h"

namespace orion::gtk {

std::string
get_markdown_viewer_script()
{
    return R"ORION_MD_JS(
(() => {
  'use strict';

  if (window !== window.top || window.__orionMarkdownViewerInit) return;

  const rawContentType = (document.contentType || '').split(';')[0].trim().toLowerCase();
  const isMarkdownMime = rawContentType === 'text/markdown' || rawContentType === 'text/x-markdown';
  let isMarkdownExt = false;
  try {
    const pathname = (location.pathname || '').toLowerCase();
    isMarkdownExt = /\.(md|markdown|mdown|mkd|mkdn)$/.test(pathname);
  } catch (_) {}

  if (!isMarkdownMime && !((rawContentType === 'text/plain' || rawContentType === '') && isMarkdownExt)) {
    return;
  }

  const body = document.body;
  if (!body) return;

  // Verify this is WebKit's synthesized plain-text document (single <pre> child)
  // so we never alter an HTML page or previously modified document.
  const bodyElems = Array.from(body.children);
  if (bodyElems.length !== 1 || bodyElems[0].tagName !== 'PRE') {
    return;
  }

  const preEl = bodyElems[0];
  const rawText = preEl.textContent || '';
  if (rawText.length > 2 * 1024 * 1024) {
    return;
  }

  window.__orionMarkdownViewerInit = true;

  // ---- Utilities & strict XSS sanitization ----

  const escapeHtml = (str) =>
    String(str)
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;')
      .replace(/'/g, '&#39;');

  const safeUrl = (raw, isImage) => {
    if (!raw) return null;
    let url = String(raw).trim();
    if (url.startsWith('<') && url.endsWith('>')) {
      url = url.slice(1, -1).trim();
    }
    if (!url) return null;
    // Strip ASCII control characters and whitespace before scheme inspection
    const normalized = url.replace(/[\u0000-\u001F\u007F\s]+/g, '').toLowerCase();
    if (
      normalized.startsWith('#') ||
      normalized.startsWith('/') ||
      normalized.startsWith('./') ||
      normalized.startsWith('../')
    ) {
      // Disallow protocol-relative javascript/etc. (// is fine for https/http only if non-file)
      if (normalized.startsWith('//') && location.protocol === 'file:') {
        return 'https:' + url;
      }
      return url;
    }
    const schemeMatch = normalized.match(/^([a-z][a-z0-9+.-]*):/);
    if (!schemeMatch) {
      // Plain relative path like "docs/guide.md" or "assets/fig.png"
      return url;
    }
    const scheme = schemeMatch[1];
    if (scheme === 'http' || scheme === 'https' || scheme === 'mailto') {
      return url;
    }
    if (scheme === 'file' && location.protocol === 'file:') {
      return url;
    }
    if (isImage && scheme === 'data') {
      if (/^data:image\/(png|jpeg|jpg|gif|webp);base64,[a-z0-9+/=]+$/i.test(normalized)) {
        return url;
      }
    }
    return null;
  };

  // ---- Lightweight, linear-time syntax highlighter ----

  const LANG_KEYWORDS = {
    js: new Set([
      'async','await','break','case','catch','class','const','continue','debugger','default',
      'delete','do','else','export','extends','false','finally','for','from','function','if',
      'import','in','instanceof','let','new','null','of','return','static','super','switch',
      'this','throw','true','try','typeof','undefined','var','void','while','with','yield',
      'interface','type','enum','implements','private','protected','public','readonly','as'
    ]),
    c: new Set([
      'auto','bool','break','case','catch','char','class','const','constexpr','continue',
      'default','delete','do','double','else','enum','explicit','extern','false','float',
      'for','friend','goto','if','inline','int','long','mutable','namespace','new','noexcept',
      'nullptr','operator','override','private','protected','public','register','return',
      'short','signed','sizeof','static','struct','switch','template','this','throw','true',
      'try','typedef','typename','union','unsigned','using','virtual','void','volatile','while',
      'uint8_t','uint16_t','uint32_t','uint64_t','int8_t','int16_t','int32_t','int64_t','size_t'
    ]),
    py: new Set([
      'False','None','True','and','as','assert','async','await','break','class','continue',
      'def','del','elif','else','except','finally','for','from','global','if','import','in',
      'is','lambda','nonlocal','not','or','pass','raise','return','try','while','with','yield'
    ]),
    rust: new Set([
      'as','async','await','break','const','continue','crate','dyn','else','enum','extern',
      'false','fn','for','if','impl','in','let','loop','match','mod','move','mut','pub',
      'ref','return','self','Self','static','struct','super','trait','true','type','unsafe',
      'use','where','while'
    ]),
    go: new Set([
      'break','case','chan','const','continue','default','defer','else','fallthrough','for',
      'func','go','goto','if','import','interface','map','package','range','return','select',
      'struct','switch','type','var','true','false','nil','iota'
    ]),
    sh: new Set([
      'if','then','else','elif','fi','for','in','do','done','while','until','case','esac',
      'function','return','exit','export','local','readonly','set','unset','shift','true','false'
    ]),
    nix: new Set([
      'assert','else','if','in','inherit','let','or','rec','then','with','true','false','null'
    ]),
    sql: new Set([
      'select','from','where','join','left','right','inner','outer','on','as','and','or',
      'not','in','is','null','insert','into','values','update','set','delete','create',
      'table','index','drop','alter','order','by','group','having','limit','offset','distinct',
      'union','all','case','when','then','else','end','asc','desc','primary','key','foreign'
    ])
  };

  const normalizeLang = (raw) => {
    const l = (raw || '').trim().toLowerCase().split(/\s+/)[0] || '';
    if (['js','javascript','jsx','ts','typescript','tsx','mjs','cjs'].includes(l)) return 'js';
    if (['c','cpp','c++','cc','cxx','h','hpp','hh','hxx','objc','java','cs'].includes(l)) return 'c';
    if (['py','python','python3'].includes(l)) return 'py';
    if (['rs','rust'].includes(l)) return 'rust';
    if (['go','golang'].includes(l)) return 'go';
    if (['sh','bash','zsh','shell','console'].includes(l)) return 'sh';
    if (['nix'].includes(l)) return 'nix';
    if (['json','jsonc'].includes(l)) return 'json';
    if (['yaml','yml','toml','ini','conf'].includes(l)) return 'kv';
    if (['diff','patch'].includes(l)) return 'diff';
    if (['sql'].includes(l)) return 'sql';
    if (['css','scss'].includes(l)) return 'css';
    if (['html','xml','svg'].includes(l)) return 'html';
    return '';
  };

  const highlightCode = (code, rawLang) => {
    const lang = normalizeLang(rawLang);
    if (!lang || code.length > 80000) return escapeHtml(code);

    if (lang === 'diff') {
      return code
        .split('\n')
        .map((line) => {
          const esc = escapeHtml(line);
          if (line.startsWith('+++') || line.startsWith('---') || line.startsWith('@@')) {
            return '<span class="tok-meta">' + esc + '</span>';
          }
          if (line.startsWith('+')) return '<span class="tok-add">' + esc + '</span>';
          if (line.startsWith('-')) return '<span class="tok-del">' + esc + '</span>';
          return esc;
        })
        .join('\n');
    }

    if (lang === 'kv') {
      return code
        .split('\n')
        .map((line) => {
          const trimmed = line.trimStart();
          if (trimmed.startsWith('#') || trimmed.startsWith(';')) {
            return '<span class="tok-com">' + escapeHtml(line) + '</span>';
          }
          const m = line.match(/^(\s*(?:-\s+)?)([A-Za-z0-9_.-]+)(\s*[:=]\s*)(.*)$/);
          if (m) {
            return (
              escapeHtml(m[1]) +
              '<span class="tok-key">' + escapeHtml(m[2]) + '</span>' +
              escapeHtml(m[3]) +
              highlightCode(m[4], 'json')
            );
          }
          if (/^\s*\[[^\]]+\]\s*$/.test(line)) {
            return '<span class="tok-meta">' + escapeHtml(line) + '</span>';
          }
          return escapeHtml(line);
        })
        .join('\n');
    }

    if (lang === 'html') {
      let out = '';
      let i = 0;
      const n = code.length;
      while (i < n) {
        if (code.startsWith('<!--', i)) {
          const end = code.indexOf('-->', i + 4);
          const stop = end < 0 ? n : end + 3;
          out += '<span class="tok-com">' + escapeHtml(code.slice(i, stop)) + '</span>';
          i = stop;
        } else if (code[i] === '<') {
          const end = code.indexOf('>', i + 1);
          if (end < 0) {
            out += escapeHtml(code.slice(i));
            break;
          }
          const tag = code.slice(i, end + 1);
          const m = tag.match(/^(<\/?)([A-Za-z0-9:_-]+)([\s\S]*?)(\/?>)$/);
          if (m) {
            let attrs = '';
            let lastIdx = 0;
            const attrRe = /([A-Za-z0-9:_-]+)(\s*=\s*)("[^"]*"|'[^']*'|[^\s>]+)/g;
            let am;
            while ((am = attrRe.exec(m[3])) !== null) {
              if (am.index > lastIdx) {
                attrs += escapeHtml(m[3].slice(lastIdx, am.index));
              }
              attrs +=
                '<span class="tok-key">' + escapeHtml(am[1]) + '</span>' +
                escapeHtml(am[2]) +
                '<span class="tok-str">' + escapeHtml(am[3]) + '</span>';
              lastIdx = attrRe.lastIndex;
            }
            if (lastIdx < m[3].length) {
              attrs += escapeHtml(m[3].slice(lastIdx));
            }
            out +=
              escapeHtml(m[1]) +
              '<span class="tok-kw">' + escapeHtml(m[2]) + '</span>' +
              attrs +
              escapeHtml(m[4]);
          } else {
            out += escapeHtml(tag);
          }
          i = end + 1;
        } else {
          const next = code.indexOf('<', i);
          const stop = next < 0 ? n : next;
          out += escapeHtml(code.slice(i, stop));
          i = stop;
        }
      }
      return out;
    }

    const kwSet = LANG_KEYWORDS[lang] || null;
    const hashComments = lang === 'py' || lang === 'sh' || lang === 'nix';
    const slashComments = lang === 'js' || lang === 'c' || lang === 'rust' || lang === 'go' || lang === 'css' || lang === 'json';
    const dashComments = lang === 'sql';
    const preproc = lang === 'c';

    let out = '';
    let i = 0;
    const n = code.length;
    while (i < n) {
      const ch = code[i];

      // C/C++ preprocessor directive at line start
      if (preproc && ch === '#' && (i === 0 || code[i - 1] === '\n')) {
        let j = i + 1;
        while (j < n && code[j] !== '\n') j++;
        out += '<span class="tok-meta">' + escapeHtml(code.slice(i, j)) + '</span>';
        i = j;
        continue;
      }

      // Line comments
      if (
        (hashComments && ch === '#') ||
        (slashComments && ch === '/' && code[i + 1] === '/') ||
        (dashComments && ch === '-' && code[i + 1] === '-')
      ) {
        let j = i + 1;
        while (j < n && code[j] !== '\n') j++;
        out += '<span class="tok-com">' + escapeHtml(code.slice(i, j)) + '</span>';
        i = j;
        continue;
      }

      // Block comments /* ... */
      if ((slashComments || lang === 'nix') && ch === '/' && code[i + 1] === '*') {
        const end = code.indexOf('*/', i + 2);
        const stop = end < 0 ? n : end + 2;
        out += '<span class="tok-com">' + escapeHtml(code.slice(i, stop)) + '</span>';
        i = stop;
        continue;
      }

      // Strings
      if (ch === '"' || ch === "'" || (ch === '`' && (lang === 'js' || lang === 'go'))) {
        const quote = ch;
        let j = i + 1;
        while (j < n && code[j] !== quote) {
          if (code[j] === '\\' && j + 1 < n) j += 2;
          else j++;
        }
        if (j < n) j++;
        const slice = code.slice(i, j);
        // JSON object keys vs string values
        if (lang === 'json' && quote === '"') {
          let k = j;
          while (k < n && (code[k] === ' ' || code[k] === '\t')) k++;
          const cls = code[k] === ':' ? 'tok-key' : 'tok-str';
          out += '<span class="' + cls + '">' + escapeHtml(slice) + '</span>';
        } else {
          out += '<span class="tok-str">' + escapeHtml(slice) + '</span>';
        }
        i = j;
        continue;
      }

      // Numbers
      if (/[0-9]/.test(ch) && (i === 0 || !/[A-Za-z0-9_]/.test(code[i - 1]))) {
        let j = i + 1;
        while (j < n && /[0-9a-fA-FxXoObB._]/.test(code[j])) j++;
        out += '<span class="tok-num">' + escapeHtml(code.slice(i, j)) + '</span>';
        i = j;
        continue;
      }

      // Identifiers & keywords
      if (/[A-Za-z_$]/.test(ch)) {
        let j = i + 1;
        while (j < n && /[A-Za-z0-9_$-]/.test(code[j])) {
          if (code[j] === '-' && lang !== 'css' && lang !== 'nix') break;
          j++;
        }
        const word = code.slice(i, j);
        const check = lang === 'sql' ? word.toLowerCase() : word;
        if (lang === 'json' && (word === 'true' || word === 'false' || word === 'null')) {
          out += '<span class="tok-kw">' + escapeHtml(word) + '</span>';
        } else if (kwSet && kwSet.has(check)) {
          out += '<span class="tok-kw">' + escapeHtml(word) + '</span>';
        } else {
          out += escapeHtml(word);
        }
        i = j;
        continue;
      }

      out += escapeHtml(ch);
      i++;
    }
    return out;
  };

  // ---- CommonMark + GFM Parser ----

  const slugCounts = Object.create(null);
  let firstH1Text = '';

  const makeSlug = (text) => {
    const base = text
      .toLowerCase()
      .replace(/[^\p{L}\p{N}\s-]/gu, '')
      .trim()
      .replace(/\s+/g, '-') || 'section';
    const count = slugCounts[base] || 0;
    slugCounts[base] = count + 1;
    return count === 0 ? base : base + '-' + count;
  };

  const stripMarkdownInlineForTitle = (text) =>
    text
      .replace(/`([^`]+)`/g, '$1')
      .replace(/!\[([^\]]*)\]\([^)]*\)/g, '$1')
      .replace(/\[([^\]]+)\]\([^)]*\)/g, '$1')
      .replace(/[*_~]+/g, '')
      .trim();

  // Reference link definitions: map<lowercased label, {url, title}>
  const refDefs = new Map();

  const parseRefTarget = (rest) => {
    let s = rest.trim();
    if (!s) return null;
    let url = '';
    let idx = 0;
    if (s[0] === '<') {
      const end = s.indexOf('>', 1);
      if (end < 0) return null;
      url = s.slice(1, end);
      idx = end + 1;
    } else {
      let depth = 0;
      while (idx < s.length && !/\s/.test(s[idx])) {
        if (s[idx] === '\\' && idx + 1 < s.length) {
          url += s[idx + 1];
          idx += 2;
          continue;
        }
        if (s[idx] === '(') depth++;
        else if (s[idx] === ')') {
          if (depth === 0) break;
          depth--;
        }
        url += s[idx];
        idx++;
      }
    }
    const after = s.slice(idx).trim();
    let title = '';
    if (after) {
      const tm = after.match(/^(?:"((?:\\.|[^"])*)"|'((?:\\.|[^'])*)'|\(((?:\\.|[^)])*)\))$/);
      if (!tm) return null;
      title = (tm[1] ?? tm[2] ?? tm[3] ?? '').replace(/\\(.)/g, '$1');
    }
    return { url, title };
  };

  // Inline parser
  const parseInline = (src) => {
    if (!src) return '';

    // 1. Extract inline code spans first into placeholders so inner syntax is untouched
    const placeholders = [];
    const stash = (html) => {
      const token = '\uE000' + placeholders.length + '\uE001';
      placeholders.push(html);
      return token;
    };

    let s = '';
    let i = 0;
    while (i < src.length) {
      if (src[i] === '\\' && i + 1 < src.length && /[\\`*_{}[\]()#+\-.!|>~]/.test(src[i + 1])) {
        s += stash(escapeHtml(src[i + 1]));
        i += 2;
        continue;
      }
      if (src[i] === '`') {
        let tickLen = 0;
        while (i + tickLen < src.length && src[i + tickLen] === '`') tickLen++;
        const closer = '`'.repeat(tickLen);
        let searchFrom = i + tickLen;
        let closeIdx = -1;
        while (searchFrom < src.length) {
          const found = src.indexOf(closer, searchFrom);
          if (found < 0) break;
          const prevOk = found === 0 || src[found - 1] !== '`';
          const nextOk = found + tickLen >= src.length || src[found + tickLen] !== '`';
          if (prevOk && nextOk) {
            closeIdx = found;
            break;
          }
          searchFrom = found + 1;
        }
        if (closeIdx >= 0) {
          let inner = src.slice(i + tickLen, closeIdx);
          if (inner.length >= 2 && inner.startsWith(' ') && inner.endsWith(' ') && /[^ ]/.test(inner)) {
            inner = inner.slice(1, -1);
          }
          s += stash('<code>' + escapeHtml(inner) + '</code>');
          i = closeIdx + tickLen;
          continue;
        }
        s += closer;
        i += tickLen;
        continue;
      }
      s += src[i++];
    }

    // 2. Parse images ![alt](dest) and links [text](dest) / [text][ref] / <autolink>
    const parseLinkOrImageAt = (str, start) => {
      const isImg = str[start] === '!';
      const openBracket = isImg ? start + 1 : start;
      if (str[openBracket] !== '[') return null;

      // Find matching closing ] allowing nested []
      let depth = 1;
      let j = openBracket + 1;
      while (j < str.length && depth > 0) {
        if (str[j] === '[') depth++;
        else if (str[j] === ']') depth--;
        j++;
      }
      if (depth !== 0) return null;
      const label = str.slice(openBracket + 1, j - 1);

      // Inline destination: (url "title")
      if (str[j] === '(') {
        let pDepth = 1;
        let k = j + 1;
        let inQuote = '';
        while (k < str.length && pDepth > 0) {
          const c = str[k];
          if (inQuote) {
            if (c === '\\' && k + 1 < str.length) { k += 2; continue; }
            if (c === inQuote) inQuote = '';
          } else {
            if (c === '"' || c === "'") inQuote = c;
            else if (c === '(') pDepth++;
            else if (c === ')') pDepth--;
          }
          k++;
        }
        if (pDepth === 0) {
          const destRaw = str.slice(j + 1, k - 1).trim();
          let url = destRaw;
          let title = '';
          const parsed = parseRefTarget(destRaw);
          if (parsed) {
            url = parsed.url;
            title = parsed.title;
          }
          const clean = safeUrl(url, isImg);
          if (clean) {
            const titleAttr = title ? ' title="' + escapeHtml(title) + '"' : '';
            if (isImg) {
              return {
                end: k,
                html: '<img src="' + escapeHtml(clean) + '" alt="' + escapeHtml(label) + '"' + titleAttr + ' loading="lazy">'
              };
            }
            return {
              end: k,
              html: '<a href="' + escapeHtml(clean) + '"' + titleAttr + '>' + parseInline(label) + '</a>'
            };
          }
          return { end: k, html: escapeHtml(label) };
        }
      }

      // Reference link: [label][ref] or [label][] or shortcut [label]
      let refKey = label;
      let endIdx = j;
      if (str[j] === '[') {
        const closeRef = str.indexOf(']', j + 1);
        if (closeRef >= 0) {
          const explicitRef = str.slice(j + 1, closeRef).trim();
          if (explicitRef) refKey = explicitRef;
          endIdx = closeRef + 1;
        }
      }
      const def = refDefs.get(refKey.trim().toLowerCase().replace(/\s+/g, ' '));
      if (def) {
        const clean = safeUrl(def.url, isImg);
        if (clean) {
          const titleAttr = def.title ? ' title="' + escapeHtml(def.title) + '"' : '';
          if (isImg) {
            return {
              end: endIdx,
              html: '<img src="' + escapeHtml(clean) + '" alt="' + escapeHtml(label) + '"' + titleAttr + ' loading="lazy">'
            };
          }
          return {
            end: endIdx,
            html: '<a href="' + escapeHtml(clean) + '"' + titleAttr + '>' + parseInline(label) + '</a>'
          };
        }
      }
      return null;
    };

    let linked = '';
    i = 0;
    while (i < s.length) {
      if (s[i] === '!' && s[i + 1] === '[') {
        const res = parseLinkOrImageAt(s, i);
        if (res) {
          linked += stash(res.html);
          i = res.end;
          continue;
        }
      } else if (s[i] === '[') {
        const res = parseLinkOrImageAt(s, i);
        if (res) {
          linked += stash(res.html);
          i = res.end;
          continue;
        }
      } else if (s[i] === '<') {
        const close = s.indexOf('>', i + 1);
        if (close > i + 1) {
          const inside = s.slice(i + 1, close);
          if (/^https?:\/\/[^\s<>]+$/i.test(inside)) {
            const clean = safeUrl(inside, false);
            if (clean) {
              linked += stash('<a href="' + escapeHtml(clean) + '">' + escapeHtml(inside) + '</a>');
              i = close + 1;
              continue;
            }
          } else if (/^[^\s@<>]+@[^\s@<>]+\.[^\s@<>]+$/.test(inside)) {
            linked += stash('<a href="mailto:' + escapeHtml(inside) + '">' + escapeHtml(inside) + '</a>');
            i = close + 1;
            continue;
          }
        }
      }
      linked += s[i++];
    }

    // 3. Escape all remaining raw HTML characters so untrusted HTML can NEVER execute
    let html = escapeHtml(linked);

    // 4. Bare GFM URLs (https://... / http://...) outside tags/placeholders
    html = html.replace(/(^|[\s(])(https?:\/\/[^\s<\uE000\uE001]+)/g, (_, lead, rawUrl) => {
      let url = rawUrl;
      let trail = '';
      while (url.length > 0 && /[.,;:!?]$/.test(url)) {
        trail = url.slice(-1) + trail;
        url = url.slice(0, -1);
      }
      while (url.endsWith(')') && (url.match(/\(/g) || []).length < (url.match(/\)/g) || []).length) {
        trail = ')' + trail;
        url = url.slice(0, -1);
      }
      return lead + stash('<a href="' + url + '">' + url + '</a>') + trail;
    });

    // 5. Hard line breaks (two+ spaces or trailing backslash before newline)
    html = html.replace(/(?:  +|\\)\n/g, '<br>\n');

    // 6. Emphasis & strikethrough (protecting intraword underscores like nvme_apple.flush_interval!)
    html = html.replace(/~~(?=\S)([\s\S]*?\S)~~/g, '<del>$1</del>');
    html = html.replace(/\*\*\*(?=\S)([\s\S]*?\S)\*\*\*/g, '<strong><em>$1</em></strong>');
    html = html.replace(/\*\*(?=\S)([\s\S]*?\S)\*\*/g, '<strong>$1</strong>');
    html = html.replace(/(^|[^A-Za-z0-9_])__(?=\S)([\s\S]*?\S)__(?=$|[^A-Za-z0-9_])/g, '$1<strong>$2</strong>');
    html = html.replace(/\*(?=\S)([^\n*]*?\S)\*/g, '<em>$1</em>');
    html = html.replace(/(^|[^A-Za-z0-9_])_(?=\S)([^\n_]*?\S)_(?=$|[^A-Za-z0-9_])/g, '$1<em>$2</em>');

    // 7. Restore stashed placeholders (recursively in case of nested links)
    let safety = 0;
    while (html.includes('\uE000') && safety++ < 10) {
      html = html.replace(/\uE000(\d+)\uE001/g, (_, idx) => placeholders[Number(idx)] ?? '');
    }
    return html;
  };

  // Split GFM table row respecting escaped \| and inline `code | spans`
  const splitTableRow = (line) => {
    let s = line.trim();
    if (s.startsWith('|')) s = s.slice(1);
    if (s.endsWith('|') && !s.endsWith('\\|')) s = s.slice(0, -1);
    const cells = [];
    let cur = '';
    let inTicks = 0;
    for (let i = 0; i < s.length; i++) {
      const ch = s[i];
      if (ch === '\\' && s[i + 1] === '|') {
        cur += '|';
        i++;
        continue;
      }
      if (ch === '`') {
        let count = 0;
        while (s[i + count] === '`') count++;
        if (inTicks === 0) inTicks = count;
        else if (inTicks === count) inTicks = 0;
        cur += '`'.repeat(count);
        i += count - 1;
        continue;
      }
      if (ch === '|' && inTicks === 0) {
        cells.push(cur.trim());
        cur = '';
        continue;
      }
      cur += ch;
    }
    cells.push(cur.trim());
    return cells;
  };

  const parseTableDelimiter = (line) => {
    const trimmed = line.trim();
    if (!trimmed.includes('|') && !/^:?-{3,}:?$/.test(trimmed)) return null;
    const cols = splitTableRow(trimmed);
    if (!cols.length) return null;
    const aligns = [];
    for (const c of cols) {
      const m = c.match(/^(:?)-{1,}(:?)$/);
      if (!m) return null;
      if (m[1] && m[2]) aligns.push('center');
      else if (m[2]) aligns.push('right');
      else if (m[1]) aligns.push('left');
      else aligns.push('');
    }
    return aligns;
  };

  const isHorizontalRule = (line) => /^\s{0,3}(?:(\*\s*){3,}|(-\s*){3,}|(_\s*){3,})$/.test(line);
  const isFenceStart = (line) => {
    const m = line.match(/^\s{0,3}(`{3,}|~{3,})\s*([^\n]*)$/);
    if (!m) return null;
    // Backtick info string cannot contain backticks
    if (m[1][0] === '`' && m[2].includes('`')) return null;
    return { ch: m[1][0], len: m[1].length, lang: m[2].trim() };
  };
  const isAtxHeading = (line) => line.match(/^\s{0,3}(#{1,6})(?:\s+(.*?))?\s*#*\s*$/);
  const isListItem = (line) => line.match(/^(\s*)([-*+]|\d{1,9}[.)])\s+(.*)$/);
  const isBlockquote = (line) => /^\s{0,3}>/.test(line);

  const ALERT_META = {
    NOTE:      { cls: 'md-alert-note',      label: 'Note',      icon: '<svg viewBox="0 0 16 16" width="15" height="15" aria-hidden="true"><path fill="currentColor" d="M8 1.5a6.5 6.5 0 1 0 0 13 6.5 6.5 0 0 0 0-13ZM0 8a8 8 0 1 1 16 0A8 8 0 0 1 0 8Zm8.75-1.25v4.5a.75.75 0 0 1-1.5 0v-4.5a.75.75 0 0 1 1.5 0ZM8 4a1 1 0 1 1 0 2 1 1 0 0 1 0-2Z"/></svg>' },
    TIP:       { cls: 'md-alert-tip',       label: 'Tip',       icon: '<svg viewBox="0 0 16 16" width="15" height="15" aria-hidden="true"><path fill="currentColor" d="M8 1.5c-2.36 0-4.25 1.88-4.25 4.2 0 1.44.71 2.71 1.8 3.48.44.31.7.81.7 1.35v.72c0 .41.34.75.75.75h2a.75.75 0 0 0 .75-.75v-.72c0-.54.26-1.04.7-1.35a4.2 4.2 0 0 0 1.8-3.48C12.25 3.38 10.36 1.5 8 1.5ZM6.5 13.25a.75.75 0 0 1 .75-.75h1.5a.75.75 0 0 1 0 1.5h-1.5a.75.75 0 0 1-.75-.75Z"/></svg>' },
    IMPORTANT: { cls: 'md-alert-important', label: 'Important', icon: '<svg viewBox="0 0 16 16" width="15" height="15" aria-hidden="true"><path fill="currentColor" d="M8 1.5a6.5 6.5 0 1 0 0 13 6.5 6.5 0 0 0 0-13ZM0 8a8 8 0 1 1 16 0A8 8 0 0 1 0 8Zm8.75-3.25v4a.75.75 0 0 1-1.5 0v-4a.75.75 0 0 1 1.5 0ZM8 10.25a1 1 0 1 1 0 2 1 1 0 0 1 0-2Z"/></svg>' },
    WARNING:   { cls: 'md-alert-warning',   label: 'Warning',   icon: '<svg viewBox="0 0 16 16" width="15" height="15" aria-hidden="true"><path fill="currentColor" d="M6.46 1.37a1.75 1.75 0 0 1 3.08 0l6.25 11.42A1.75 1.75 0 0 1 14.25 15H1.75a1.75 1.75 0 0 1-1.54-2.21ZM8 5.25a.75.75 0 0 0-.75.75v3a.75.75 0 0 0 1.5 0V6A.75.75 0 0 0 8 5.25Zm0 6a1 1 0 1 0 0 2 1 1 0 0 0 0-2Z"/></svg>' },
    CAUTION:   { cls: 'md-alert-caution',   label: 'Caution',   icon: '<svg viewBox="0 0 16 16" width="15" height="15" aria-hidden="true"><path fill="currentColor" d="M4.47.22A.75.75 0 0 1 5 0h6c.2 0 .39.08.53.22l4.25 4.25c.14.14.22.33.22.53v6a.75.75 0 0 1-.22.53l-4.25 4.25a.75.75 0 0 1-.53.22H5a.75.75 0 0 1-.53-.22L.22 11.53A.75.75 0 0 1 0 11V5c0-.2.08-.39.22-.53ZM8 4.25a.75.75 0 0 0-.75.75v3.5a.75.75 0 0 0 1.5 0V5A.75.75 0 0 0 8 4.25Zm0 6.25a1 1 0 1 0 0 2 1 1 0 0 0 0-2Z"/></svg>' }
  };

  let codeBlockCounter = 0;
  const codeBlockTexts = [];

  const renderCodeBlock = (code, lang) => {
    const id = codeBlockCounter++;
    codeBlockTexts.push(code);
    const displayLang = (lang || '').trim().split(/\s+/)[0] || '';
    const langBadge = displayLang
      ? '<span class="md-code-lang">' + escapeHtml(displayLang) + '</span>'
      : '<span class="md-code-lang"></span>';
    return (
      '<div class="md-code-block">' +
        '<div class="md-code-head">' +
          langBadge +
          '<button type="button" class="md-copy-btn" data-code-idx="' + id + '" aria-label="Copy code">' +
            'Copy' +
          '</button>' +
        '</div>' +
        '<pre><code>' + highlightCode(code, displayLang) + '</code></pre>' +
      '</div>'
    );
  };

  const renderBlocks = (lines) => {
    let html = '';
    let i = 0;
    const n = lines.length;

    while (i < n) {
      const line = lines[i];

      // Blank line
      if (/^\s*$/.test(line)) {
        i++;
        continue;
      }

      // Fenced code block
      const fence = isFenceStart(line);
      if (fence) {
        const bodyLines = [];
        i++;
        const closeRe = new RegExp('^\\s{0,3}' + fence.ch + '{' + fence.len + ',}\\s*$');
        while (i < n && !closeRe.test(lines[i])) {
          bodyLines.push(lines[i]);
          i++;
        }
        if (i < n) i++; // consume closing fence
        html += renderCodeBlock(bodyLines.join('\n'), fence.lang);
        continue;
      }

      // ATX heading
      const hm = isAtxHeading(line);
      if (hm) {
        const level = hm[1].length;
        const content = (hm[2] || '').trim();
        const plain = stripMarkdownInlineForTitle(content);
        if (level === 1 && !firstH1Text && plain) {
          firstH1Text = plain;
        }
        const slug = makeSlug(plain);
        html +=
          '<h' + level + ' id="' + escapeHtml(slug) + '">' +
            '<a class="md-anchor" href="#' + escapeHtml(slug) + '" aria-label="Link to section">#</a>' +
            parseInline(content) +
          '</h' + level + '>';
        i++;
        continue;
      }

      // Horizontal rule (check before list because `---` / `* * *` overlaps)
      if (isHorizontalRule(line)) {
        html += '<hr>';
        i++;
        continue;
      }

      // Blockquote / GitHub Alert
      if (isBlockquote(line)) {
        const qLines = [];
        while (i < n && isBlockquote(lines[i])) {
          qLines.push(lines[i].replace(/^\s{0,3}>\s?/, ''));
          i++;
        }
        const alertMatch = qLines.length > 0 && qLines[0].trim().match(/^\[!(NOTE|TIP|IMPORTANT|WARNING|CAUTION)\]$/i);
        if (alertMatch) {
          const meta = ALERT_META[alertMatch[1].toUpperCase()];
          const innerHtml = renderBlocks(qLines.slice(1));
          html +=
            '<div class="md-alert ' + meta.cls + '">' +
              '<div class="md-alert-title">' + meta.icon + '<span>' + meta.label + '</span></div>' +
              '<div class="md-alert-body">' + innerHtml + '</div>' +
            '</div>';
        } else {
          html += '<blockquote>' + renderBlocks(qLines) + '</blockquote>';
        }
        continue;
      }

      // GFM Table (header row + delimiter row)
      if (i + 1 < n && line.includes('|')) {
        const aligns = parseTableDelimiter(lines[i + 1]);
        const headCells = aligns ? splitTableRow(line) : null;
        if (aligns && headCells && headCells.length === aligns.length) {
          i += 2;
          const bodyRows = [];
          while (i < n && !/^\s*$/.test(lines[i]) && lines[i].includes('|') && !isFenceStart(lines[i]) && !isAtxHeading(lines[i])) {
            bodyRows.push(splitTableRow(lines[i]));
            i++;
          }
          let t = '<div class="md-table-wrap"><table><thead><tr>';
          for (let c = 0; c < aligns.length; c++) {
            const st = aligns[c] ? ' style="text-align:' + aligns[c] + '"' : '';
            t += '<th' + st + '>' + parseInline(headCells[c] || '') + '</th>';
          }
          t += '</tr></thead>';
          if (bodyRows.length) {
            t += '<tbody>';
            for (const row of bodyRows) {
              t += '<tr>';
              for (let c = 0; c < aligns.length; c++) {
                const st = aligns[c] ? ' style="text-align:' + aligns[c] + '"' : '';
                t += '<td' + st + '>' + parseInline(row[c] || '') + '</td>';
              }
              t += '</tr>';
            }
            t += '</tbody>';
          }
          t += '</table></div>';
          html += t;
          continue;
        }
      }

      // Lists (unordered & ordered, nested, with GFM task items)
      const lm = isListItem(line);
      if (lm) {
        const baseIndent = lm[1].replace(/\t/g, '  ').length;
        const isOrdered = /^\d/.test(lm[2]);
        const startNum = isOrdered ? parseInt(lm[2], 10) : 1;
        const items = [];

        while (i < n) {
          const cur = lines[i];
          if (/^\s*$/.test(cur)) {
            // Peek ahead: if next non-blank line continues this list or indented content, keep going
            let peek = i + 1;
            while (peek < n && /^\s*$/.test(lines[peek])) peek++;
            if (peek >= n) break;
            const nextLm = isListItem(lines[peek]);
            const nextIndent = (lines[peek].match(/^(\s*)/)[1] || '').replace(/\t/g, '  ').length;
            if (
              (nextLm && nextLm[1].replace(/\t/g, '  ').length === baseIndent && (/^\d/.test(nextLm[2]) === isOrdered)) ||
              nextIndent > baseIndent
            ) {
              if (items.length) items[items.length - 1].lines.push('');
              i++;
              continue;
            }
            break;
          }

          if (isHorizontalRule(cur)) break;

          const curLm = isListItem(cur);
          const curIndent = (cur.match(/^(\s*)/)[1] || '').replace(/\t/g, '  ').length;
          if (curLm && curIndent === baseIndent && (/^\d/.test(curLm[2]) === isOrdered)) {
            items.push({ lines: [curLm[3]] });
            i++;
            continue;
          }
          if (curIndent > baseIndent && items.length) {
            const stripAmt = Math.min(curIndent, baseIndent + 2);
            const expanded = cur.replace(/\t/g, '  ');
            items[items.length - 1].lines.push(expanded.slice(stripAmt));
            i++;
            continue;
          }
          break;
        }

        const tag = isOrdered ? 'ol' : 'ul';
        const startAttr = isOrdered && startNum !== 1 ? ' start="' + startNum + '"' : '';
        let hasTasks = false;
        const renderedItems = items.map((item) => {
          let first = item.lines[0] || '';
          let taskPrefix = '';
          const tm = first.match(/^\[([ xX])\]\s+(.*)$/);
          if (tm) {
            hasTasks = true;
            const checked = tm[1].toLowerCase() === 'x';
            taskPrefix =
              '<input type="checkbox" class="md-task-cb" disabled' +
              (checked ? ' checked' : '') +
              '>';
            item.lines[0] = tm[2];
          }
          // Check if item has nested blocks (sublists, code blocks, blank lines, quotes)
          const hasNested = item.lines.length > 1 && item.lines.some((l, idx) =>
            idx > 0 && (/^\s*$/.test(l) || isListItem(l) || isFenceStart(l) || isBlockquote(l))
          );
          if (hasNested) {
            // Render first line inline if followed directly by sublist, else full blocks
            const firstBlockLines = [];
            let restIdx = 0;
            while (restIdx < item.lines.length && !/^\s*$/.test(item.lines[restIdx]) && !isListItem(item.lines[restIdx]) && !isFenceStart(item.lines[restIdx]) && !isBlockquote(item.lines[restIdx])) {
              firstBlockLines.push(item.lines[restIdx]);
              restIdx++;
            }
            const headHtml = firstBlockLines.length
              ? '<div class="md-li-head">' + taskPrefix + parseInline(firstBlockLines.join('\n')) + '</div>'
              : taskPrefix;
            const tailHtml = restIdx < item.lines.length ? renderBlocks(item.lines.slice(restIdx)) : '';
            return '<li' + (taskPrefix ? ' class="md-task-item"' : '') + '>' + headHtml + tailHtml + '</li>';
          }
          return (
            '<li' + (taskPrefix ? ' class="md-task-item"' : '') + '>' +
              taskPrefix + parseInline(item.lines.join('\n')) +
            '</li>'
          );
        });
        html += '<' + tag + startAttr + (hasTasks ? ' class="md-task-list"' : '') + '>' + renderedItems.join('') + '</' + tag + '>';
        continue;
      }

      // Indented code block (4+ spaces or leading tab)
      if (/^(?: {4}|\t)/.test(line)) {
        const codeLines = [];
        while (i < n && (/^(?: {4}|\t)/.test(lines[i]) || /^\s*$/.test(lines[i]))) {
          codeLines.push(lines[i].replace(/^(?: {4}|\t)/, ''));
          i++;
        }
        while (codeLines.length && /^\s*$/.test(codeLines[codeLines.length - 1])) {
          codeLines.pop();
        }
        html += renderCodeBlock(codeLines.join('\n'), '');
        continue;
      }

      // Paragraph (or Setext heading if next line is === or ---)
      const paraLines = [line];
      i++;
      while (i < n) {
        const cur = lines[i];
        if (/^\s*$/.test(cur)) break;
        // Setext heading underline right under paragraph
        if (/^\s{0,3}(=+|-+)\s*$/.test(cur) && paraLines.length === 1) {
          const level = cur.trim()[0] === '=' ? 1 : 2;
          const content = paraLines[0].trim();
          const plain = stripMarkdownInlineForTitle(content);
          if (level === 1 && !firstH1Text && plain) firstH1Text = plain;
          const slug = makeSlug(plain);
          html +=
            '<h' + level + ' id="' + escapeHtml(slug) + '">' +
              '<a class="md-anchor" href="#' + escapeHtml(slug) + '" aria-label="Link to section">#</a>' +
              parseInline(content) +
            '</h' + level + '>';
          i++;
          paraLines.length = 0;
          break;
        }
        if (
          isFenceStart(cur) ||
          isAtxHeading(cur) ||
          isHorizontalRule(cur) ||
          isBlockquote(cur) ||
          isListItem(cur) ||
          (i + 1 < n && cur.includes('|') && parseTableDelimiter(lines[i + 1]))
        ) {
          break;
        }
        paraLines.push(cur);
        i++;
      }
      if (paraLines.length) {
        html += '<p>' + parseInline(paraLines.join('\n')) + '</p>';
      }
    }

    return html;
  };

  // ---- Preprocess: normalize lines, extract YAML frontmatter & ref link definitions ----

  const allLines = rawText.replace(/\r\n?/g, '\n').split('\n');
  let frontmatterHtml = '';
  let bodyStart = 0;

  // Optional YAML frontmatter at very start of document
  if (allLines.length >= 3 && allLines[0].trim() === '---') {
    let closeIdx = -1;
    for (let k = 1; k < Math.min(allLines.length, 80); k++) {
      const t = allLines[k].trim();
      if (t === '---' || t === '...') {
        closeIdx = k;
        break;
      }
    }
    if (closeIdx > 1) {
      const pairs = [];
      let validYaml = true;
      for (let k = 1; k < closeIdx; k++) {
        const l = allLines[k];
        if (/^\s*$/.test(l) || /^\s*#/.test(l)) continue;
        const m = l.match(/^\s*([A-Za-z0-9_.-]+)\s*:\s*(.*)$/);
        if (m) {
          pairs.push([m[1], m[2].replace(/^['"]|['"]$/g, '').trim()]);
        } else if (/^\s+-\s+/.test(l) && pairs.length) {
          const val = l.replace(/^\s+-\s+/, '').trim();
          pairs[pairs.length - 1][1] = pairs[pairs.length - 1][1]
            ? pairs[pairs.length - 1][1] + ', ' + val
            : val;
        } else {
          validYaml = false;
          break;
        }
      }
      if (validYaml && pairs.length > 0) {
        frontmatterHtml =
          '<div class="md-frontmatter">' +
            pairs
              .filter(([, v]) => v.length > 0)
              .map(([k, v]) =>
                '<span class="md-fm-item"><span class="md-fm-key">' + escapeHtml(k) + '</span>' +
                '<span class="md-fm-val">' + escapeHtml(v) + '</span></span>'
              )
              .join('') +
          '</div>';
        bodyStart = closeIdx + 1;
      }
    }
  }

  // First pass outside fenced blocks: collect reference link definitions
  const docLines = [];
  let inFence = null;
  for (let i = bodyStart; i < allLines.length; i++) {
    const line = allLines[i];
    if (inFence) {
      const closeRe = new RegExp('^\\s{0,3}' + inFence.ch + '{' + inFence.len + ',}\\s*$');
      if (closeRe.test(line)) inFence = null;
      docLines.push(line);
      continue;
    }
    const f = isFenceStart(line);
    if (f) {
      inFence = f;
      docLines.push(line);
      continue;
    }
    const rm = line.match(/^\s{0,3}\[([^\]]+)\]:\s*(.+)$/);
    if (rm) {
      const parsed = parseRefTarget(rm[2]);
      if (parsed && parsed.url) {
        const key = rm[1].trim().toLowerCase().replace(/\s+/g, ' ');
        if (!refDefs.has(key)) refDefs.set(key, parsed);
        continue;
      }
    }
    docLines.push(line);
  }

  const renderedHtml = frontmatterHtml + renderBlocks(docLines);

  // ---- Build crisp flat Cirrus UI (Light + Dark, zero gradients) ----

  const head = document.head || document.documentElement.insertBefore(document.createElement('head'), body);

  const ensureMeta = (name, content) => {
    let m = head.querySelector('meta[name="' + name + '"]');
    if (!m) {
      m = document.createElement('meta');
      m.setAttribute('name', name);
      head.appendChild(m);
    }
    m.setAttribute('content', content);
    return m;
  };

  ensureMeta('color-scheme', 'light dark');
  ensureMeta('viewport', 'width=device-width, initial-scale=1');

  const darkMq = window.matchMedia ? window.matchMedia('(prefers-color-scheme: dark)') : null;
  const syncThemeMeta = () => {
    const isDark = !!(darkMq && darkMq.matches);
    ensureMeta('theme-color', isDark ? '#161618' : '#ffffff');
  };
  syncThemeMeta();
  if (darkMq && darkMq.addEventListener) {
    darkMq.addEventListener('change', syncThemeMeta);
  }

  if (!document.title) {
    let fallbackName = '';
    try {
      const seg = decodeURIComponent((location.pathname || '').split('/').pop() || '');
      fallbackName = seg;
    } catch (_) {}
    document.title = firstH1Text || fallbackName || 'Markdown';
  }

  const style = document.createElement('style');
  style.id = 'cirrus-markdown-viewer-style';
  style.textContent = `
    :root {
      color-scheme: light dark;
      --md-bg: #ffffff;
      --md-fg: #1d1d1f;
      --md-muted: #6e6e73;
      --md-surface: #f5f5f7;
      --md-surface-2: #ebebef;
      --md-code-inline-bg: rgba(0, 0, 0, 0.055);
      --md-border: rgba(0, 0, 0, 0.10);
      --md-border-subtle: rgba(0, 0, 0, 0.065);
      --md-link: #0066cc;
      --md-pill-bg: rgba(245, 245, 247, 0.92);
      --md-pill-active-bg: #ffffff;
      --md-pill-active-fg: #1d1d1f;
      --md-tok-kw: #9b2393;
      --md-tok-str: #c41a16;
      --md-tok-com: #707f8c;
      --md-tok-num: #1c00cf;
      --md-tok-key: #0b4f79;
      --md-tok-meta: #643820;
      --md-tok-add: #1a7f37;
      --md-tok-del: #cf222e;
      --md-alert-note: #0969da;
      --md-alert-note-bg: rgba(9, 105, 218, 0.07);
      --md-alert-tip: #1a7f37;
      --md-alert-tip-bg: rgba(26, 127, 55, 0.07);
      --md-alert-important: #8250df;
      --md-alert-important-bg: rgba(130, 80, 223, 0.07);
      --md-alert-warning: #9a6700;
      --md-alert-warning-bg: rgba(154, 103, 0, 0.08);
      --md-alert-caution: #cf222e;
      --md-alert-caution-bg: rgba(207, 34, 46, 0.07);
    }

    @media (prefers-color-scheme: dark) {
      :root {
        --md-bg: #161618;
        --md-fg: #ececef;
        --md-muted: #98989f;
        --md-surface: #1e1e22;
        --md-surface-2: #27272c;
        --md-code-inline-bg: rgba(255, 255, 255, 0.085);
        --md-border: rgba(255, 255, 255, 0.11);
        --md-border-subtle: rgba(255, 255, 255, 0.07);
        --md-link: #4da3ff;
        --md-pill-bg: rgba(34, 34, 38, 0.92);
        --md-pill-active-bg: #36363c;
        --md-pill-active-fg: #f5f5f7;
        --md-tok-kw: #fc5fa3;
        --md-tok-str: #fc6a5d;
        --md-tok-com: #7f8c98;
        --md-tok-num: #d0bf69;
        --md-tok-key: #67b7a4;
        --md-tok-meta: #fd8f3f;
        --md-tok-add: #3fb950;
        --md-tok-del: #f85149;
        --md-alert-note: #58a6ff;
        --md-alert-note-bg: rgba(88, 166, 255, 0.10);
        --md-alert-tip: #3fb950;
        --md-alert-tip-bg: rgba(63, 185, 80, 0.10);
        --md-alert-important: #a371f7;
        --md-alert-important-bg: rgba(163, 113, 247, 0.10);
        --md-alert-warning: #d29922;
        --md-alert-warning-bg: rgba(210, 153, 34, 0.11);
        --md-alert-caution: #f85149;
        --md-alert-caution-bg: rgba(248, 81, 73, 0.10);
      }
    }

    *, *::before, *::after { box-sizing: border-box; }

    html, body {
      margin: 0;
      padding: 0;
      background-color: var(--md-bg);
      color: var(--md-fg);
      font-family: -apple-system, BlinkMacSystemFont, "SF Pro Text", "Inter", system-ui, "Segoe UI", sans-serif;
      font-size: 15.5px;
      line-height: 1.68;
      -webkit-font-smoothing: antialiased;
      text-rendering: optimizeLegibility;
    }

    /* Floating Rendered / Raw segmented pill */
    .md-toolbar {
      position: fixed;
      top: 14px;
      right: 16px;
      z-index: 9999;
      display: inline-flex;
      align-items: center;
      gap: 2px;
      padding: 3px;
      border-radius: 999px;
      background-color: var(--md-pill-bg);
      border: 1px solid var(--md-border);
      opacity: 0.58;
      transition: opacity 140ms ease;
    }
    .md-toolbar:hover,
    .md-toolbar:focus-within {
      opacity: 1;
    }
    .md-mode-btn {
      appearance: none;
      border: none;
      background: transparent;
      color: var(--md-muted);
      font: 500 12px/1 -apple-system, BlinkMacSystemFont, "SF Pro Text", system-ui, sans-serif;
      padding: 6px 11px;
      border-radius: 999px;
      cursor: pointer;
      transition: background-color 120ms ease, color 120ms ease;
    }
    .md-mode-btn:hover {
      color: var(--md-fg);
    }
    .md-mode-btn[aria-pressed="true"] {
      background-color: var(--md-pill-active-bg);
      color: var(--md-pill-active-fg);
      box-shadow: 0 1px 2px rgba(0, 0, 0, 0.14);
    }
    .md-mode-btn:focus-visible,
    .md-copy-btn:focus-visible,
    .md-article a:focus-visible {
      outline: 2px solid var(--md-link);
      outline-offset: 2px;
    }

    /* Rendered article */
    .md-article {
      max-width: 860px;
      margin: 0 auto;
      padding: 32px 28px 80px;
      word-wrap: break-word;
      overflow-wrap: break-word;
    }

    .md-article > :first-child { margin-top: 0; }
    .md-article > :last-child { margin-bottom: 0; }

    /* Raw source view */
    pre.md-raw-source {
      margin: 0;
      padding: 54px 28px 80px;
      background-color: var(--md-bg);
      color: var(--md-fg);
      font-family: "SF Mono", ui-monospace, "JetBrains Mono", Menlo, Consolas, monospace;
      font-size: 13.5px;
      line-height: 1.62;
      white-space: pre-wrap;
      word-wrap: break-word;
      overflow-wrap: anywhere;
    }
    .md-hidden {
      display: none !important;
    }

    /* YAML frontmatter bar */
    .md-frontmatter {
      display: flex;
      flex-wrap: wrap;
      gap: 6px 12px;
      padding: 10px 14px;
      margin: 0 0 24px;
      border-radius: 10px;
      background-color: var(--md-surface);
      border: 1px solid var(--md-border-subtle);
      font-size: 12.5px;
      line-height: 1.45;
    }
    .md-fm-item {
      display: inline-flex;
      gap: 6px;
      align-items: baseline;
    }
    .md-fm-key {
      color: var(--md-muted);
      font-weight: 600;
    }
    .md-fm-val {
      color: var(--md-fg);
    }

    /* Headings */
    .md-article h1,
    .md-article h2,
    .md-article h3,
    .md-article h4,
    .md-article h5,
    .md-article h6 {
      position: relative;
      margin: 1.55em 0 0.6em;
      font-weight: 650;
      line-height: 1.28;
      letter-spacing: -0.015em;
      scroll-margin-top: 24px;
    }
    .md-article h1 {
      font-size: 1.95em;
      letter-spacing: -0.025em;
      padding-bottom: 0.32em;
      border-bottom: 1px solid var(--md-border);
    }
    .md-article h2 {
      font-size: 1.42em;
      padding-bottom: 0.26em;
      border-bottom: 1px solid var(--md-border-subtle);
    }
    .md-article h3 { font-size: 1.18em; }
    .md-article h4 { font-size: 1.02em; }
    .md-article h5 { font-size: 0.92em; color: var(--md-muted); }
    .md-article h6 { font-size: 0.86em; color: var(--md-muted); }

    .md-anchor {
      position: absolute;
      left: -1.1em;
      padding-right: 0.3em;
      color: var(--md-muted);
      text-decoration: none;
      opacity: 0;
      font-weight: 500;
      transition: opacity 120ms ease;
    }
    .md-article h1:hover .md-anchor,
    .md-article h2:hover .md-anchor,
    .md-article h3:hover .md-anchor,
    .md-article h4:hover .md-anchor,
    .md-article h5:hover .md-anchor,
    .md-article h6:hover .md-anchor,
    .md-anchor:focus-visible {
      opacity: 0.7;
    }

    /* Paragraphs & inline */
    .md-article p {
      margin: 0 0 1em;
    }
    .md-article a {
      color: var(--md-link);
      text-decoration: none;
    }
    .md-article a:hover {
      text-decoration: underline;
      text-underline-offset: 2px;
    }
    .md-article strong { font-weight: 650; }
    .md-article del { color: var(--md-muted); }
    .md-article hr {
      border: 0;
      border-top: 1px solid var(--md-border);
      margin: 1.8em 0;
    }

    /* Inline code */
    .md-article code {
      font-family: "SF Mono", ui-monospace, "JetBrains Mono", Menlo, Consolas, monospace;
      font-size: 0.875em;
      padding: 0.15em 0.42em;
      border-radius: 5px;
      background-color: var(--md-code-inline-bg);
    }

    /* Code blocks */
    .md-code-block {
      margin: 1.15em 0 1.25em;
      border-radius: 10px;
      background-color: var(--md-surface);
      border: 1px solid var(--md-border-subtle);
      overflow: hidden;
    }
    .md-code-head {
      display: flex;
      align-items: center;
      justify-content: space-between;
      padding: 6px 10px 6px 14px;
      border-bottom: 1px solid var(--md-border-subtle);
      background-color: var(--md-surface);
      min-height: 32px;
    }
    .md-code-lang {
      font-family: "SF Mono", ui-monospace, "JetBrains Mono", Menlo, Consolas, monospace;
      font-size: 11.5px;
      color: var(--md-muted);
      text-transform: lowercase;
      user-select: none;
    }
    .md-copy-btn {
      appearance: none;
      border: 1px solid var(--md-border);
      background-color: var(--md-bg);
      color: var(--md-muted);
      font: 500 11.5px/1 -apple-system, BlinkMacSystemFont, "SF Pro Text", system-ui, sans-serif;
      padding: 4px 9px;
      border-radius: 6px;
      cursor: pointer;
      transition: color 120ms ease, background-color 120ms ease;
    }
    .md-copy-btn:hover {
      color: var(--md-fg);
      background-color: var(--md-surface-2);
    }
    .md-code-block pre {
      margin: 0;
      padding: 14px 16px;
      overflow-x: auto;
      font-family: "SF Mono", ui-monospace, "JetBrains Mono", Menlo, Consolas, monospace;
      font-size: 13px;
      line-height: 1.58;
      tab-size: 4;
    }
    .md-code-block pre code {
      background: transparent;
      padding: 0;
      border-radius: 0;
      font-size: inherit;
    }

    /* Syntax tokens */
    .tok-kw   { color: var(--md-tok-kw); }
    .tok-str  { color: var(--md-tok-str); }
    .tok-com  { color: var(--md-tok-com); font-style: italic; }
    .tok-num  { color: var(--md-tok-num); }
    .tok-key  { color: var(--md-tok-key); }
    .tok-meta { color: var(--md-tok-meta); }
    .tok-add  { color: var(--md-tok-add); }
    .tok-del  { color: var(--md-tok-del); }

    /* Tables */
    .md-table-wrap {
      margin: 1.15em 0 1.25em;
      overflow-x: auto;
      border-radius: 10px;
      border: 1px solid var(--md-border);
    }
    .md-article table {
      width: 100%;
      border-collapse: collapse;
      font-size: 0.93em;
      line-height: 1.52;
    }
    .md-article thead th {
      background-color: var(--md-surface);
      font-weight: 600;
      text-align: left;
      padding: 9px 13px;
      border-bottom: 1px solid var(--md-border);
      white-space: nowrap;
    }
    .md-article tbody td {
      padding: 8px 13px;
      border-top: 1px solid var(--md-border-subtle);
      vertical-align: top;
    }
    .md-article tbody tr:first-child td {
      border-top: none;
    }
    .md-article tbody tr:nth-child(even) {
      background-color: rgba(128, 128, 140, 0.035);
    }

    /* Blockquotes & Alerts */
    .md-article blockquote {
      margin: 1.1em 0;
      padding: 0.15em 0 0.15em 1em;
      border-left: 3px solid var(--md-border);
      color: var(--md-muted);
    }
    .md-article blockquote > :first-child { margin-top: 0; }
    .md-article blockquote > :last-child { margin-bottom: 0; }

    .md-alert {
      margin: 1.15em 0;
      padding: 12px 15px;
      border-radius: 10px;
      border-left: 3.5px solid var(--md-alert-note);
      background-color: var(--md-alert-note-bg);
    }
    .md-alert-title {
      display: flex;
      align-items: center;
      gap: 7px;
      font-weight: 650;
      font-size: 0.92em;
      margin-bottom: 6px;
      color: var(--md-alert-note);
    }
    .md-alert-body > :first-child { margin-top: 0; }
    .md-alert-body > :last-child { margin-bottom: 0; }
    .md-alert-tip       { border-left-color: var(--md-alert-tip); background-color: var(--md-alert-tip-bg); }
    .md-alert-tip       .md-alert-title { color: var(--md-alert-tip); }
    .md-alert-important { border-left-color: var(--md-alert-important); background-color: var(--md-alert-important-bg); }
    .md-alert-important .md-alert-title { color: var(--md-alert-important); }
    .md-alert-warning   { border-left-color: var(--md-alert-warning); background-color: var(--md-alert-warning-bg); }
    .md-alert-warning   .md-alert-title { color: var(--md-alert-warning); }
    .md-alert-caution   { border-left-color: var(--md-alert-caution); background-color: var(--md-alert-caution-bg); }
    .md-alert-caution   .md-alert-title { color: var(--md-alert-caution); }

    /* Lists & Task lists */
    .md-article ul,
    .md-article ol {
      margin: 0.5em 0 1em;
      padding-left: 1.65em;
    }
    .md-article li {
      margin: 0.28em 0;
    }
    .md-article li > ul,
    .md-article li > ol {
      margin: 0.28em 0 0.28em;
    }
    .md-article ul.md-task-list {
      list-style: none;
      padding-left: 0.35em;
    }
    .md-task-item {
      display: flex;
      align-items: baseline;
      gap: 8px;
    }
    .md-task-cb {
      margin: 0;
      accent-color: var(--md-link);
      transform: translateY(1px);
    }

    /* Images */
    .md-article img {
      max-width: 100%;
      height: auto;
      border-radius: 8px;
    }

    @media (max-width: 1140px) {
      .md-article { padding-top: 54px; }
    }

    @media (max-width: 640px) {
      .md-article { padding: 54px 18px 64px; }
      .md-anchor { display: none; }
    }

    @media print {
      .md-toolbar, .md-copy-btn, .md-anchor { display: none !important; }
      .md-article { max-width: none; padding: 0; }
      .md-code-block, .md-table-wrap, .md-alert { break-inside: avoid; }
    }
  `;
  head.appendChild(style);

  // Preserve original <pre> cleanly for Raw toggle
  preEl.removeAttribute('style');
  preEl.className = 'md-raw-source md-hidden';

  const toolbar = document.createElement('div');
  toolbar.className = 'md-toolbar';
  toolbar.setAttribute('role', 'group');
  toolbar.setAttribute('aria-label', 'Markdown view mode');

  const btnRendered = document.createElement('button');
  btnRendered.type = 'button';
  btnRendered.className = 'md-mode-btn';
  btnRendered.textContent = 'Rendered';
  btnRendered.setAttribute('aria-pressed', 'true');

  const btnRaw = document.createElement('button');
  btnRaw.type = 'button';
  btnRaw.className = 'md-mode-btn';
  btnRaw.textContent = 'Raw';
  btnRaw.setAttribute('aria-pressed', 'false');

  toolbar.appendChild(btnRendered);
  toolbar.appendChild(btnRaw);

  const article = document.createElement('article');
  article.className = 'md-article';
  article.innerHTML = renderedHtml;

  body.insertBefore(toolbar, preEl);
  body.insertBefore(article, preEl);

  const setMode = (mode) => {
    const isRaw = mode === 'raw';
    article.classList.toggle('md-hidden', isRaw);
    preEl.classList.toggle('md-hidden', !isRaw);
    btnRendered.setAttribute('aria-pressed', isRaw ? 'false' : 'true');
    btnRaw.setAttribute('aria-pressed', isRaw ? 'true' : 'false');
    document.documentElement.setAttribute('data-cirrus-markdown', isRaw ? 'raw' : 'rendered');
  };

  btnRendered.addEventListener('click', () => setMode('rendered'));
  btnRaw.addEventListener('click', () => setMode('raw'));
  document.documentElement.setAttribute('data-cirrus-markdown', 'rendered');

  // Wire Copy buttons for fenced code blocks
  article.addEventListener('click', (ev) => {
    const btn = ev.target && ev.target.closest ? ev.target.closest('.md-copy-btn') : null;
    if (!btn) return;
    const idx = Number(btn.getAttribute('data-code-idx'));
    const text = codeBlockTexts[idx];
    if (typeof text !== 'string') return;
    const markCopied = () => {
      btn.textContent = 'Copied';
      setTimeout(() => { btn.textContent = 'Copy'; }, 1400);
    };
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(text).then(markCopied, () => {
        const ta = document.createElement('textarea');
        ta.value = text;
        ta.style.cssText = 'position:fixed;opacity:0;pointer-events:none;';
        body.appendChild(ta);
        ta.select();
        try { document.execCommand('copy'); markCopied(); } catch (_) {}
        ta.remove();
      });
    } else {
      const ta = document.createElement('textarea');
      ta.value = text;
      ta.style.cssText = 'position:fixed;opacity:0;pointer-events:none;';
      body.appendChild(ta);
      ta.select();
      try { document.execCommand('copy'); markCopied(); } catch (_) {}
      ta.remove();
    }
  });

  // Scroll to hash heading if URL had a fragment
  if (location.hash && location.hash.length > 1) {
    try {
      const targetId = decodeURIComponent(location.hash.slice(1));
      const target = document.getElementById(targetId);
      if (target) target.scrollIntoView();
    } catch (_) {}
  }
})();
)ORION_MD_JS";
}

} // namespace orion::gtk
