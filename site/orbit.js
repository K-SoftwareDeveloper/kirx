// Landing page — documentation shortcuts
(() => {
  'use strict';

  const hero = document.querySelector('.home .hero');
  if (!hero) return;

  const ja = document.documentElement.lang === 'ja';
  const intro = hero.querySelector('.intro');
  const wrap = hero.querySelector('.wrap');
  const navigation = document.querySelector('.site-head .site-nav');

  hero.querySelector('.sky')?.remove();
  hero.querySelector('.motion-toggle')?.remove();
  hero.querySelector('.prism')?.remove();

  const features = document.querySelector('.home .features');
  if (features) {
    features.id = 'language';
    features.setAttribute('aria-label', ja ? 'KIRX の特徴' : 'Language features');
  }

  if (!intro || !wrap || !navigation) return;

  const releases = document.createElement('div');
  releases.className = 'home-releases';
  intro.querySelectorAll('a.release').forEach(link => releases.append(link));
  if (releases.childElementCount) intro.prepend(releases);

  const entries = [
    ['guide.html', ja
      ? '最初のプログラムからウィンドウ描画まで'
      : 'From your first program to drawing in a window'],
    ['reference.html', ja
      ? '言語の構文、型、演算子を調べる'
      : 'Look up syntax, types and operators'],
    ['stdlib.html', ja
      ? '標準ライブラリの機能と使い方を調べる'
      : 'Explore standard library APIs and examples'],
    ['tools.html', ja
      ? 'ビルドや開発に使うコマンドを確認する'
      : 'Find commands for building and developing projects'],
  ];

  const docs = document.createElement('nav');
  docs.className = 'home-docs';
  docs.setAttribute('aria-labelledby', 'home-docs-title');

  const heading = document.createElement('h2');
  heading.id = 'home-docs-title';
  heading.textContent = ja ? 'ドキュメント' : 'Documentation';
  docs.append(heading);

  for (const [href, description] of entries) {
    const source = navigation.querySelector(`a[href="${href}"]`);
    if (!source) continue;

    const link = document.createElement('a');
    link.href = source.getAttribute('href');

    const title = document.createElement('strong');
    title.textContent = source.textContent.trim();

    const detail = document.createElement('span');
    detail.textContent = description;

    const arrow = document.createElement('span');
    arrow.className = 'home-docs-arrow';
    arrow.setAttribute('aria-hidden', 'true');
    arrow.textContent = '→';

    link.append(title, detail, arrow);
    docs.append(link);
  }

  if (docs.childElementCount > 1) {
    wrap.append(docs);
    wrap.classList.add('has-docs');
  }
})();
