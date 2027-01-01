const root = document.documentElement;
let preference;
try { preference = localStorage.getItem('kirx-theme'); } catch { /* Storage may be disabled. */ }

function applyTheme() {
  const light = preference === 'light';
  root.dataset.theme = light ? 'light' : 'dark';
  document.querySelector('meta[name=theme-color]').content = light ? '#fbfcff' : '#080a12';
}
applyTheme();
root.classList.add('js');

document.addEventListener('DOMContentLoaded', () => {
  const ja = root.lang === 'ja';
  const text = ja
    ? { dark: 'ダークモードに切り替える', light: 'ライトモードに切り替える', copy: 'コピー', copied: 'コピーしました', failed: 'コピーできませんでした' }
    : { dark: 'Switch to dark mode', light: 'Switch to light mode', copy: 'Copy', copied: 'Copied', failed: 'Could not copy' };
  if (document.body.dataset.copyLabel) text.copy = document.body.dataset.copyLabel;

  // テーマ切り替えボタン
  const theme = document.querySelector('.theme-btn');
  function updateTheme() {
    applyTheme();
    theme.setAttribute('aria-label', root.dataset.theme === 'light' ? text.dark : text.light);
  }
  updateTheme();
  theme.addEventListener('click', () => {
    preference = root.dataset.theme === 'light' ? 'dark' : 'light';
    try { localStorage.setItem('kirx-theme', preference); } catch { /* Session only. */ }
    updateTheme();
  });

  const menu = document.querySelector('.menu-btn');
  const nav = document.querySelector('.site-nav');
  function openMenu(open) {
    menu.setAttribute('aria-expanded', String(open));
    nav.classList.toggle('open', open);
  }
  menu.addEventListener('click', () => {
    const open = !nav.classList.contains('open');
    openMenu(open);
    if (open) nav.querySelector('a').focus();
  });
  document.addEventListener('click', e => {
    if (!menu.contains(e.target)) openMenu(false);
  });
  document.addEventListener('keydown', e => {
    if (e.key === 'Escape' && nav.classList.contains('open')) {
      openMenu(false);
      menu.focus();
    }
  });
  document.addEventListener('focusin', e => {
    if (!nav.contains(e.target) && !menu.contains(e.target)) openMenu(false);
  });

  // コードの色付け（kirx と shell）
  const esc = s => s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
  const kw = new Set('auto break case class const continue default defer else enum escaping extern false fn for if import in interface match module null override panic private protected public ref return self shared static struct super this true unique unsafe virtual weak while operator'.split(' '));
  const ty = new Set('int uint i8 i16 i32 i64 u8 u16 u32 u64 isize usize f32 f64 float double bool char string void List Map Set Result Ok Err'.split(' '));
  const ksRe = /(\/\/[^\n]*|\/\*[\s\S]*?\*\/)|("""[\s\S]*?"""|r?"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\])')|(\b\d[\d_]*(?:\.\d+)?(?:[eE][-+]?\d+)?(?:[iuf]\d+)?\b|\b0[xb][0-9A-Fa-f_]+\b)|([A-Za-z_]\w*)/g;
  const paint = (cls, s) => `<span class="t-${cls}">${esc(s)}</span>`;
  const highlightKs = src => {
    let out = '', last = 0;
    for (const m of src.matchAll(ksRe)) {
      out += esc(src.slice(last, m.index));
      const [t, com, str, num, word] = m;
      if (com) out += paint('com', t);
      else if (str) out += paint('str', t);
      else if (num) out += paint('num', t);
      else if (kw.has(word)) out += paint('kw', t);
      else if (ty.has(word) || /^[A-Z]/.test(word)) out += paint('ty', t);
      else if (src[m.index + t.length] === '(') out += paint('fn', t);
      else out += esc(t);
      last = m.index + t.length;
    }
    return out + esc(src.slice(last));
  };
  const highlightSh = src => src.split('\n').map(line => {
    const i = line.search(/(^|\s)#/);
    if (i < 0) return esc(line);
    return esc(line.slice(0, i)) + paint('com', line.slice(i));
  }).join('\n');
  const highlightToml = src => src.split('\n').map(line => {
    if (/^\s*\[/.test(line)) return paint('kw', line);
    return esc(line).replace(/(&quot;|")([^"]*)"/g, (_, q, s) => `<span class="t-str">"${s}"</span>`);
  }).join('\n');
  for (const el of document.querySelectorAll('pre > code')) {
    const src = el.textContent;
    if (el.classList.contains('ks')) el.innerHTML = highlightKs(src);
    else if (el.classList.contains('sh')) el.innerHTML = highlightSh(src);
    else if (el.classList.contains('toml')) el.innerHTML = highlightToml(src);
  }

  // コピーするボタン
  const icon = path => `<svg width="17" height="17" viewBox="0 0 24 24" stroke="currentColor" fill="none" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="${path}"/></svg>`;
  const copyIcon = icon('M10 8h9q2 0 2 2v9q0 2-2 2h-9q-2 0-2-2v-9q0-2 2-2ZM4 16q-1 0-1-2V5q0-2 2-2h9q2 0 2 1');
  const downloadIcon = icon('M12 3v12m-5-5 5 5 5-5M4 15v4q0 2 2 2h12q2 0 2-2v-4');
  for (const pre of document.querySelectorAll('pre')) {
    const code = pre.querySelector('code');
    if (!code) continue;
    const src = code.textContent;
    const controls = document.createElement('div');
    const bar = pre.closest('.sample')?.querySelector('.file-bar');
    if (bar) {
      controls.className = 'file-actions';
      const save = document.createElement('a');
      save.className = 'download';
      save.download = bar.textContent;
      save.href = 'data:text/plain;charset=utf-8,' + encodeURIComponent(src + '\n');
      save.title = ja ? 'ファイルを保存' : 'Download file';
      save.setAttribute('aria-label', save.title);
      save.innerHTML = downloadIcon;
      controls.append(save);
      bar.append(controls);

      const numbers = document.createElement('span');
      numbers.className = 'numbers';
      numbers.setAttribute('aria-hidden', 'true');
      numbers.textContent = src.split('\n').map((_, i) => i + 1).join('\n');
      pre.prepend(numbers);
    } else {
      controls.className = 'copy-box';
      pre.before(controls);
      controls.append(pre);
      if (pre.closest('.doc')) {
        const label = document.createElement('div');
        label.className = 'code-label';
        label.textContent = { ks: 'KIRX', sh: 'Shell', toml: 'TOML' }[code.className]
          || (ja ? 'テキスト' : 'Text');
        controls.prepend(label);
      }
    }

    const b = document.createElement('button');
    b.type = 'button';
    b.className = 'copy';
    b.title = text.copy;
    b.setAttribute('aria-label', text.copy);
    b.innerHTML = copyIcon;
    let timeout;
    b.addEventListener('click', async () => {
      clearTimeout(timeout);
      try {
        await navigator.clipboard.writeText(src);
        b.dataset.status = text.copied;
        b.innerHTML = icon('M5 12l5 5 10-11');
      } catch {
        b.dataset.status = text.failed;
      }
      b.setAttribute('aria-label', b.dataset.status);
      timeout = setTimeout(() => {
        delete b.dataset.status;
        b.innerHTML = copyIcon;
        b.setAttribute('aria-label', text.copy);
      }, 1800);
    });
    controls.append(b);
  }

  // Only add keyboard stops where the reader actually needs to scroll.
  if ('ResizeObserver' in window) {
    const scrollers = new ResizeObserver(entries => {
      for (const { target } of entries) {
        if (target.scrollWidth > target.clientWidth) target.tabIndex = 0;
        else target.removeAttribute('tabindex');
      }
    });
    document.querySelectorAll('pre, .table, .sig').forEach(el => scrollers.observe(el));
  }

  // Keep the development preview separate from published releases.
  // Retire it automatically when the latest release changes.
  const release = document.querySelector('.home .intro a.release');
  if (release?.textContent.includes('v0.7.0')) {
    const preview = document.createElement('a');
    preview.className = 'release';
    preview.href = 'changelog.html#v0.8.0';
    const version = document.createElement('strong');
    version.textContent = 'v0.8.0';
    preview.append(version, ja ? '開発中 ↗' : 'In development ↗');
    release.after(' ', preview);
  }

  const latest = document.querySelector('.history .versions a');
  const stableSection = document.getElementById('v0.7.0');
  if (latest?.hash === '#v0.7.0' && stableSection && !document.getElementById('v0.8.0')) {
    const previewLink = document.createElement('a');
    previewLink.href = '#v0.8.0';
    const status = document.createElement('span');
    status.textContent = ja ? '開発中' : 'Preview';
    previewLink.append('v0.8.0', status);
    previewLink.setAttribute('aria-label', ja ? 'v0.8.0 開発中' : 'v0.8.0 in development');
    latest.after(previewLink);

    const previewSection = document.createElement('section');
    previewSection.id = 'v0.8.0';
    previewSection.hidden = true;
    previewSection.innerHTML = ja ? `
      <div class="version-meta"><strong>v0.8.0</strong><span>開発中・未リリース</span></div>
      <h2>ゲームの性能計測とデバッグをもっと手軽に</h2>
      <p>ゲームループの処理時間やメモリ使用量を調べ、描画を続けながらシェーダーを編集できるようになります。</p>
      <div class="note"><b>開発版について</b><p>以下は <code>main</code> ブランチに反映済みの機能です。現在の最新リリースは <a href="#v0.7.0">v0.7.0</a> です。正式公開までに仕様が変わる場合があります。</p></div>
      <h3>並列処理と性能計測</h3>
      <ul>
        <li>ジョブシステムとワーカーごとのメモリアリーナを追加しました。並列処理で使う一時メモリをワーカー単位で管理できます。</li>
        <li>ゲームループのベンチマークで、フレームごとの処理時間を計測できます。</li>
        <li>増分ビルドのベンチマークで、ソースを変更してから再ビルドが完了するまでの時間を調べられます。</li>
        <li>フレーム単位の CPU 処理時間とメモリの計測結果を CSV に出力できます。</li>
      </ul>
      <p><a href="https://github.com/K-SoftwareDeveloper/kirx/blob/main/docs/game-performance.md">ゲームの性能計測ガイド ↗</a></p>
      <h3>ビルドとデバッグ</h3>
      <ul>
        <li>Release ビルドでリンク時最適化（LTO）とプロファイルに基づく最適化（PGO）を設定できます。</li>
        <li><code>KIRX_RELEASE_DEBUG=1</code> を指定すると、デバッグ情報を含む Release ビルドを作成できます。</li>
        <li>Vulkan と DirectX 12 の GPU デバッグを支援する機能を追加しました。</li>
        <li>Vulkan の三角形サンプルで、実行中にシェーダーと背景色を再読み込みできます。</li>
      </ul>
      <p><a href="https://github.com/K-SoftwareDeveloper/kirx/blob/main/docs/debugging.md">デバッグガイド ↗</a> · <a href="https://github.com/K-SoftwareDeveloper/kirx/tree/main/examples/gfx/triangle">三角形サンプル ↗</a></p>
      <div class="note warn"><b>既知の問題と今後の対応</b><ul>
        <li><a href="https://github.com/K-SoftwareDeveloper/kirx/issues/218">#218</a> ゲームループ内の不要なコピーと参照カウント操作を削減する最適化は未反映です。</li>
        <li><a href="https://github.com/K-SoftwareDeveloper/kirx/issues/239">#239</a> Vulkan のホットリロード試験で終了時に報告された 128 バイトのメモリリークを調査しています。</li>
      </ul></div>
      <a class="source" href="https://github.com/K-SoftwareDeveloper/kirx/tree/main">GitHub で開発版のソースを見る ↗</a>
    ` : `
      <div class="version-meta"><strong>v0.8.0</strong><span>In development · Unreleased</span></div>
      <h2>Profile game loops and debug rendering</h2>
      <p>Measure frame times and memory use, then edit shaders while your application continues to render.</p>
      <div class="note"><b>Development preview</b><p>These features are available on the <code>main</code> branch. The latest published release is <a href="#v0.7.0">v0.7.0</a>. Details may change before release.</p></div>
      <h3>Parallel processing and performance measurement</h3>
      <ul>
        <li>Use the job system and per-worker memory arenas to manage temporary storage for parallel workloads.</li>
        <li>Measure frame times with the game loop benchmark.</li>
        <li>Measure the time required to rebuild a project after source changes with the incremental build benchmark.</li>
        <li>Export per-frame CPU timing and memory measurements to CSV.</li>
      </ul>
      <p><a href="https://github.com/K-SoftwareDeveloper/kirx/blob/main/docs/game-performance.md">Game performance guide ↗</a></p>
      <h3>Builds and debugging</h3>
      <ul>
        <li>Configure link-time optimization (LTO) and profile-guided optimization (PGO) for Release builds.</li>
        <li>Set <code>KIRX_RELEASE_DEBUG=1</code> to retain debugging information in Release builds.</li>
        <li>Use the new GPU debugging support for Vulkan and DirectX 12.</li>
        <li>Reload shaders and background colors while the Vulkan triangle example is running.</li>
      </ul>
      <p><a href="https://github.com/K-SoftwareDeveloper/kirx/blob/main/docs/debugging.md">Debugging guide ↗</a> · <a href="https://github.com/K-SoftwareDeveloper/kirx/tree/main/examples/gfx/triangle">Triangle example ↗</a></p>
      <div class="note warn"><b>Known issues and remaining work</b><ul>
        <li><a href="https://github.com/K-SoftwareDeveloper/kirx/issues/218">#218</a> Optimizations to reduce unnecessary copies and reference count operations in game loops are still pending.</li>
        <li><a href="https://github.com/K-SoftwareDeveloper/kirx/issues/239">#239</a> A 128-byte memory leak reported at shutdown during Vulkan hot-reload testing is under investigation.</li>
      </ul></div>
      <a class="source" href="https://github.com/K-SoftwareDeveloper/kirx/tree/main">Development source on GitHub ↗</a>
    `;
    stableSection.after(previewSection);
  }

  // Published versions also work as ordinary section anchors without JavaScript.
  const versions = [...document.querySelectorAll('.versions a')];
  if (versions.length) {
    const selectVersion = () => {
      const current = versions.find(a => a.hash === location.hash) || versions[0];
      for (const link of versions) {
        document.getElementById(link.hash.slice(1)).hidden = link !== current;
        if (link === current) link.setAttribute('aria-current', 'location');
        else link.removeAttribute('aria-current');
      }
      document.querySelector('.lang-switch').hash = current.hash;
    };
    selectVersion();
    window.addEventListener('hashchange', selectVersion);
  }

  const toc = document.querySelector('.toc details');
  if (toc) {
    const book = toc.closest('.book');
    const lookup = toc.closest('.lookup');
    const summary = toc.querySelector('summary');
    const narrow = matchMedia('(max-width: 1023px)');
    summary.textContent = ja ? '目次と検索' : 'Contents and search';
    toc.open = !narrow.matches;
    narrow.addEventListener('change', () => { toc.open = !narrow.matches; });
    toc.addEventListener('click', e => {
      if (narrow.matches && e.target.closest('a')) toc.open = false;
    });

    const outline = toc.querySelector('.outline');
    const links = [...outline.querySelectorAll('a')];
    const sections = links.map(a => document.getElementById(a.hash.slice(1)));
    const search = document.createElement('label');
    search.className = 'search';
    search.innerHTML = icon('M18 10a8 8 0 1 1-16 0 8 8 0 1 1 16 0m-2 6 6 6');
    const input = document.createElement('input');
    input.type = 'search';
    input.placeholder = book ? (ja ? 'ガイドの見出しを検索' : 'Search the guide')
      : (ja ? '見出し・API を検索' : 'Search headings & APIs');
    input.setAttribute('aria-label', input.placeholder);
    search.append(input);
    const results = document.createElement('div');
    results.className = 'results';
    results.hidden = true;
    const matchCount = document.createElement('div');
    matchCount.className = 'match-count';
    matchCount.setAttribute('role', 'status');
    outline.before(search);
    if (lookup) outline.before(matchCount);
    outline.before(results);

    const entries = [];
    const entryKey = s => s.toLowerCase().normalize('NFKC');
    const compact = s => entryKey(s).replace(/[^a-z0-9_]/g, '');
    function addPermalink(container, id, label) {
      const a = document.createElement('a');
      a.className = 'permalink';
      a.href = '#' + id;
      a.setAttribute('aria-label', (ja ? '直リンク: ' : 'Permalink: ') + label);
      a.innerHTML = icon('M10 13a4 4 0 0 0 6 .4l4-4a4 4 0 0 0-5.6-5.6l-2.2 2.2m1.8 5a4 4 0 0 0-6-.4l-4 4a4 4 0 0 0 5.6 5.6l2.2-2.2');
      container.append(a);
    }
    for (const section of sections) {
      const h2 = section.querySelector('h2');
      const heading = h2.textContent;
      entries.push({ id: section.id, label: heading });
      if (lookup) {
        const tag = document.createElement('span');
        tag.className = 'section-tag';
        tag.textContent = '§ ' + String(sections.indexOf(section) + 1).padStart(2, '0');
        tag.setAttribute('aria-hidden', 'true');
        h2.prepend(tag);
        addPermalink(h2, section.id, heading);
      }
      // Maintain the original numbered anchors on generated subheadings.
      const parts = [...section.querySelectorAll('h3, .api, code[id]')];
      if (lookup) parts.push(...section.querySelectorAll('tr[id], [data-symbol]'));
      parts.forEach((item, i) => {
        if (!item.id) item.id = section.id + '-heading-' + i;
        const rowFunctions = item.matches('tr') ? item.querySelectorAll('td:first-child code') : [];
        const signatures = item.querySelectorAll('.sig');
        for (const node of rowFunctions.length ? rowFunctions : signatures.length ? signatures : [item]) {
          const label = node.dataset.symbol || node.textContent.trim();
          entries.push({ id: item.id, label, heading, api: node.matches('code, [data-symbol]'), scope: section.id });
        }
        if (lookup && signatures.length) {
          addPermalink(signatures[0].parentElement, item.id, signatures[0].textContent);
        } else if (lookup && item.matches('h3, [data-symbol]')) {
          addPermalink(item, item.id, item.dataset.symbol || item.textContent);
        } else if (lookup && rowFunctions.length) {
          addPermalink(rowFunctions[0].parentElement, item.id, rowFunctions[0].textContent);
        }
      });
    }
    input.addEventListener('input', () => {
      const query = input.value.trim().toLowerCase();
      outline.hidden = !!query;
      results.hidden = !query;
      results.replaceChildren();
      toc.parentElement.scrollTop = 0;
      if (!query) return;
      let matches = entries;
      if (lookup) {
        const normalizedQuery = entryKey(query);
        const tokens = normalizedQuery.split(/\s+/);
        matches = entries.map(entry => {
          const { id, label, heading, scope } = entry;
          const key = entryKey([id, label, heading].filter(Boolean).join(' '));
          const symbol = label.match(/\b(\w+)\(/)?.[1];
          const path = compact((scope || '') + (symbol || id));
          const qualified = tokens.length === 1 && /[.:]/.test(normalizedQuery) && /[a-z_]/.test(normalizedQuery)
            && path.includes(compact(normalizedQuery).replace(/^(std|gfx)/, ''));
          const exact = symbol === normalizedQuery || entryKey(label) === normalizedQuery;
          return { ...entry, score: qualified || exact ? 2 : key.includes(normalizedQuery) ? 1 : 0,
            matched: qualified || tokens.every(token => key.includes(token)) };
        }).filter(entry => entry.matched).sort((a, b) => b.score - a.score);
        matchCount.textContent = ja ? '検索結果 ' + matches.length + ' 件'
          : matches.length + (matches.length === 1 ? ' result' : ' results');

      }
      for (const { id, label, heading, api } of matches) {
        const key = id.toLowerCase().replace('-', '.');
        if (!lookup && !label.toLowerCase().includes(query) && !key.includes(query)) continue;
        const a = document.createElement('a');
        a.href = '#' + id;
        if (lookup && api) a.className = 'result-api';
        a.textContent = label;
        if (heading) {
          const context = document.createElement('small');
          context.textContent = heading;
          a.prepend(context);
        }
        results.append(a);
      }
      if (!results.childElementCount) results.textContent = ja ? '該当する項目はありません' : 'No results';
    });
    input.addEventListener('keydown', e => {
      if (!e.isComposing && e.key === 'Enter') {
        const hit = results.querySelector('a');
        if (!results.hidden && hit) {
          e.preventDefault();
          hit.click();
        }
      }
    });
    if (lookup) {
      toc.addEventListener('keydown', event => {
        if (event.key !== 'Escape') return;
        if (input.value) {
          input.value = '';
          input.dispatchEvent(new Event('input'));
          input.focus();
        } else if (narrow.matches) {
          toc.open = false;
          summary.focus();
        }
      });
      // Moving focus to the entry also places keyboard users at the same point.
      function focusDestination(event) {
        const link = event.target.closest('a[href^="#"]');
        if (!link || event.defaultPrevented || event.metaKey || event.ctrlKey || event.shiftKey || event.altKey) return;
        const target = document.getElementById(link.hash.slice(1));
        if (!target) return;
        const heading = target.querySelector('h2') || target;
        // Wait for the narrow disclosure to close before changing focus.
        requestAnimationFrame(() => {
          if (location.hash !== link.hash) return;
          heading.tabIndex = -1;
          heading.focus({ preventScroll: true });
          target.scrollIntoView({ block: 'start' });
        });
      }
      toc.addEventListener('click', focusDestination);
      lookup.querySelector('.prose').addEventListener('click', focusDestination);
    }

    // Follow the current chapter in both scroll directions.
    let active;
    function markSection(index) {
      const link = links[Math.max(0, index)];
      if (active === link) return;
      active?.removeAttribute('aria-current');
      active = link;
      active.setAttribute('aria-current', 'location');
      if (!toc.open || outline.hidden || toc.matches(':focus-within')) return;
      const panel = toc.parentElement;
      const y = active.getBoundingClientRect().top - panel.getBoundingClientRect().top;
      if (y < 68 || y + active.offsetHeight > panel.clientHeight) {
        panel.scrollTop += y - panel.clientHeight / 2;
      }
    }
    if (book) {
      const folio = book.querySelector('.folio');
      const number = folio.querySelector('.page-number');
      const progress = folio.querySelector('progress');
      const bookmark = folio.querySelector('.bookmark');
      const resume = document.createElement('a');
      resume.className = 'resume';
      search.before(resume);
      progress.max = sections.length;
      folio.hidden = false;
      const bookmarkKey = 'kirx-guide-bookmark';
      const digits = n => String(n).padStart(2, '0');
      let saved;
      try { saved = localStorage.getItem(bookmarkKey); } catch { /* In-memory only. */ }

      function updateBookmark() {
        const index = sections.findIndex(section => section.id === saved);
        resume.hidden = index < 0;
        if (index >= 0) {
          resume.href = links[index].hash;
          resume.textContent = (ja ? 'しおり' : 'Bookmark') + ' · ' + digits(index + 1)
            + ' ' + links[index].textContent;
        }
        const here = active === links[index];
        bookmark.setAttribute('aria-pressed', String(here));
        bookmark.title = here ? (ja ? 'しおりを外す' : 'Remove bookmark')
          : (ja ? 'このページにしおりを挟む' : 'Bookmark this page');
      }
      bookmark.addEventListener('click', () => {
        const id = active.hash.slice(1);
        saved = id === saved ? null : id;
        try {
          if (saved) localStorage.setItem(bookmarkKey, saved);
          else localStorage.removeItem(bookmarkKey);
        } catch { /* Still usable on this page without storage. */ }
        updateBookmark();
      });
      toc.addEventListener('keydown', event => {
        if (narrow.matches && event.key === 'Escape' && !input.value) {
          toc.open = false;
          toc.querySelector('summary').focus();
        }
      });
      toc.addEventListener('click', event => {
        const anchor = event.target.closest('a');
        if (!anchor) return;
        if (input.value) {
          input.value = '';
          input.dispatchEvent(new Event('input'));
        }
        if (anchor.hash === location.hash) {
          event.preventDefault();
          turnPage(false);
        }
      });
      const title = document.title;
      function turnPage(initial) {
        const target = document.getElementById(location.hash.slice(1));
        if (target?.id === 'main' && active) return;
        const page = target?.closest('section') || sections[0];
        const heading = page.querySelector('h2');
        for (const section of sections) section.classList.toggle('current', section === page);
        book.classList.add('paged');
        const index = sections.indexOf(page);
        const step = digits(index + 1) + ' / ' + sections.length;
        number.textContent = (ja ? 'レッスン ' : 'Lesson ') + step;
        toc.querySelector('summary').textContent = (ja ? '目次と検索' : 'Contents and search') + '　' + step;
        progress.value = index + 1;
        markSection(index);
        updateBookmark();
        document.title = heading.textContent + ' · ' + title;
        document.querySelector('.lang-switch').hash = location.hash;
        if (!target || target.id === 'main') return;
        // Reveal the page before following a deep link, including search results.
        const start = target === page || target.id === 'cover' ? book.querySelector('.prose') : target;
        if (!initial) {
          const focus = target === page ? heading : target;
          focus.tabIndex = -1;
          focus.focus({ preventScroll: true });
        }
        start.scrollIntoView();
      }
      window.addEventListener('hashchange', () => turnPage(false));
      turnPage(true);
      // Native fragment scrolling runs after DOMContentLoaded. Keep the folio
      // reachable below the sticky navigation on direct lesson links as well.
      if (location.hash) {
        window.addEventListener('pageshow', () => turnPage(true), { once: true });
      }
    } else {
      function follow() {
        const index = sections.findLastIndex(section => section.getBoundingClientRect().top <= 180);
        markSection(index);
      }
      window.addEventListener('scroll', follow, { passive: true });
      if (lookup) {
        function carryHash() {
          const peer = document.querySelector('.lang-switch');
          if (lookup.classList.contains('library')) {
            peer.hash = location.hash;
          } else {
            // Japanese and English subheadings differ. Switch to the same top-level topic.
            const target = document.getElementById(location.hash.slice(1));
            peer.hash = target?.closest('section')?.id || '';
          }
        }
        window.addEventListener('hashchange', carryHash);
        carryHash();
      }
      follow();
    }
  }

  // Without JavaScript each link jumps to the corresponding complete listing.
  const list = document.querySelector('.samples');
  if (list) {
    list.setAttribute('role', 'tablist');
    list.setAttribute('aria-labelledby', 'tour-title');
    list.setAttribute('aria-orientation', 'horizontal');
    const tabs = [...list.querySelectorAll('a')];
    const panels = tabs.map(tab => document.querySelector(tab.hash));
    function show(index) {
      tabs.forEach((tab, i) => {
        tab.setAttribute('aria-selected', String(i === index));
        tab.tabIndex = i === index ? 0 : -1;
        panels[i].hidden = i !== index;
      });
    }
    tabs.forEach((tab, i) => {
      tab.setAttribute('role', 'tab');
      tab.setAttribute('aria-controls', panels[i].id);
      panels[i].setAttribute('role', 'tabpanel');
      panels[i].setAttribute('aria-labelledby', tab.id);
      tab.addEventListener('click', e => {
        e.preventDefault();
        show(i);
      });
      tab.addEventListener('keydown', e => {
        const next = { ArrowRight: i + 1, ArrowLeft: i - 1,
          Home: 0, End: tabs.length - 1, ' ': i }[e.key];
        if (next === undefined) return;
        e.preventDefault();
        const index = (next + tabs.length) % tabs.length;
        show(index);
        tabs[index].focus();
      });
    });
    const hash = () => {
      const i = tabs.findIndex(tab => tab.hash === location.hash);
      if (i >= 0) show(i);
    };
    show(0);
    hash();
    window.addEventListener('hashchange', hash);
  }
});
