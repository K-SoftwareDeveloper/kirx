"""GitHub Pages 用の日英サイトに正式リリース情報と対応環境を反映する。"""

from __future__ import annotations

import argparse
from html import escape
from pathlib import Path
import re
import shutil

if __package__:
    from .release_docs import update_documents
else:
    from release_docs import update_documents


VERSION = "v0.9.0"
PREVIOUS = "v0.8.0"
BASE = "v0.7.0"
DATE = "2027-01-01"
PREVIOUS_DATE = "2026-12-30"
REPOSITORY = "https://github.com/K-SoftwareDeveloper/kirx"
ASSETS = (
    "kirx-0.9.0-linux-x86_64.tar.gz",
    "kirx-0.9.0-source.tar.gz",
    "kirx.vsix",
    "SHA256SUMS",
)

CONTENT = {
    "en": {
        "latest": "Latest",
        "heading": "New syntax for functions, types and modules",
        "items": (
            "Declare functions with fn and write value parameters as name: Type.",
            "Organize methods with impl and named groups such as Player.combat.",
            "Initialize fields with init(.name) and use drop for cleanup.",
            "Use :: for modules, static members and enum cases, and . for instance members.",
            "Split implementations across files with part and give imports an alias with as.",
            "Use typed lambdas and omit parentheses around supported control expressions.",
            "Navigate, complete and rename symbols across implementation files in the editor.",
            "Reduce unnecessary copies when extracting Result and optional values.",
            "Fix a race between starting threads and waiting for completion.",
            "Trace Vulkan rendering with event labels and pipeline names in the triangle example.",
        ),
        "compatibility": "Existing function declarations remain supported. Variable declarations, references and statement semicolons are unchanged.",
        "platform": "KIRX v0.9.0 officially supports Linux only. Windows and macOS support is temporarily suspended.",
        "terminal": "Open a Linux terminal and run this command.",
        "guide": "Migration guide for v0.9.0 ↗",
        "guide_file": "migration-0.9.0.en.md",
        "release": "Release notes and downloads ↗",
        "source": "Source on GitHub ↗",
        "downloads": "Downloads",
        "assets": ("Linux x86_64", "Source archive", "VS Code extension", "SHA-256 checksums"),
        "requirements": "The Linux binary requires compatible glibc and libstdc++ libraries. Building KIRX programs requires Clang 19 or GCC 14 or newer.",
        "known": "Known issues",
        "warnings": "Additional strict GCC 16 checks report null-dereference warnings in semantic analysis.",
        "gpu": "RenderDoc validation is still in progress",
        "leak": "A Vulkan shutdown leak observed during testing is under investigation",
        "previous_heading": "Game performance, parallel jobs and debugging",
        "previous_items": (
            "A work-stealing job system and per-worker arenas.",
            "Frame-time, allocation and incremental-build benchmarks.",
            "Optional LTO and PGO for C++ release builds with Clang and GCC.",
            "Optimized builds with debug information and a VS Code debugging guide.",
            "Frame-level CPU and memory profiling with CSV export.",
            "Vulkan and DirectX 12 debugging helpers for resource names and events.",
            "Shader and background hot reload in the Vulkan triangle example.",
        ),
        "previous_scope": "Additional copy and reference-count optimizations were not included in v0.8.0",
        "old_preview": "Preview",
    },
    "ja": {
        "latest": "最新",
        "heading": "関数、型、モジュールに新しい構文を導入",
        "items": (
            "fn で関数を宣言し、値引数を name: Type の形式で記述できます。",
            "impl と Player.combat のような名前付きグループでメソッドを整理できます。",
            "init(.name) でフィールドを初期化し、drop で破棄処理を記述できます。",
            "モジュール・静的メンバー・列挙値に :: を、インスタンスのメンバーに . を使えます。",
            "part で実装を複数ファイルに分割し、as でモジュールに別名を付けられます。",
            "型付きラムダと制御構文の括弧省略に対応しました。",
            "分割したファイルをまたいだ補完、定義移動、名前の変更に対応しました。",
            "Result と省略可能型から値を取り出す際の不要なコピーを削減しました。",
            "スレッドの起動と終了待ちが同時に発生する場合の競合を修正しました。",
            "Vulkan の三角形サンプルにイベントラベルとパイプライン名を追加しました。",
        ),
        "compatibility": "従来の関数宣言も使用できます。変数宣言、参照、文末のセミコロンは従来どおりです。",
        "platform": "KIRX v0.9.0 の正式サポートは Linux のみです。Windows と macOS のサポートは一時休止しています。",
        "terminal": "Linux のターミナルを開き、次のコマンドを実行してください。",
        "guide": "v0.9.0 への移行ガイドを読む ↗",
        "guide_file": "migration-0.9.0.md",
        "release": "リリース情報とダウンロード ↗",
        "source": "GitHub でソースを見る ↗",
        "downloads": "ダウンロード",
        "assets": ("Linux x86_64", "ソースコード", "VS Code 拡張", "SHA-256 チェックサム"),
        "requirements": "Linux バイナリには互換性のある glibc と libstdc++ が必要です。KIRX プログラムのビルドには Clang 19 以上または GCC 14 以上を使用してください。",
        "known": "既知の問題",
        "warnings": "GCC 16 の追加の厳格な検査で、意味解析に null-dereference 警告が報告されています。",
        "gpu": "RenderDoc での実機確認を進めています。",
        "leak": "Vulkan の終了時に報告されたメモリリークを調査しています。",
        "previous_heading": "ゲームの性能計測、並列処理とデバッグ",
        "previous_items": (
            "ワークスティーリング方式のジョブシステムとワーカー別の Arena を追加しました。",
            "フレーム処理時間、メモリ確保、増分ビルドの計測ツールを追加しました。",
            "Clang・GCC の C++ Release ビルドで LTO と PGO を選択できます。",
            "最適化したビルドにデバッグ情報を付け、VS Code で調査できます。",
            "フレーム単位の CPU とメモリの記録を CSV に出力できます。",
            "Vulkan・DirectX 12 のリソース名とイベントマーカーを扱う補助 API を追加しました。",
            "Vulkan の三角形サンプルでシェーダーと背景色を再読み込みできます。",
        ),
        "previous_scope": "コピー・参照カウント削減の追加最適化は v0.8.0 には含まれていません。",
        "old_preview": "開発中",
    },
}


def replace_once(text: str, old: str, new: str, path: Path) -> str:
    if text.count(old) != 1:
        raise ValueError(f"{path}: expected one occurrence of {old!r}")
    return text.replace(old, new, 1)


def guide_url(language: str) -> str:
    return f'{REPOSITORY}/blob/{VERSION}/docs/guide/{CONTENT[language]["guide_file"]}'


def link(url: str, label: str) -> str:
    return f'<a href="{escape(url, quote=True)}">{escape(label)}</a>'


def issue(number: int) -> str:
    return link(f"{REPOSITORY}/issues/{number}", f"#{number}")


def release_section(language: str, version: str) -> str:
    c = CONTENT[language]
    if version not in (VERSION, PREVIOUS):
        raise ValueError(f"Unknown release {version}")
    current = version == VERSION
    date = DATE if current else PREVIOUS_DATE
    heading = c["heading"] if current else c["previous_heading"]
    items = c["items"] if current else c["previous_items"]
    lines = [
        f'<section id="{version}">',
        f'<div class="version-meta"><strong>{version}</strong>'
        f'<time datetime="{date}">{date}</time></div>',
        f'<h2>{escape(heading)}</h2>',
        '<ul>',
        *(f'<li>{escape(item)}</li>' for item in items),
        '</ul>',
    ]
    if current:
        lines.extend((
            f'<p>{escape(c["compatibility"])}</p>',
            f'<p>{link(guide_url(language), c["guide"])}</p>',
            f'<h3>{escape(c["downloads"])}</h3>',
            f'<p>{escape(c["platform"])}</p>',
            f'<p>{escape(c["requirements"])}</p>',
            '<ul>',
        ))
        for name, label in zip(ASSETS, c["assets"]):
            url = f"{REPOSITORY}/releases/download/{version}/{name}"
            lines.append(f'<li>{link(url, label)}</li>')
        lines.extend((
            '</ul>',
            f'<h3>{escape(c["known"])}</h3>',
            '<ul>',
            f'<li>{escape(c["warnings"])}</li>',
            f'<li>{escape(c["gpu"])} {issue(222)}</li>',
            f'<li>{escape(c["leak"])} {issue(239)}</li>',
            '</ul>',
        ))
    else:
        lines.extend((
            f'<p>{escape(c["previous_scope"])} {issue(218)}</p>',
            f'<p>{escape(c["leak"])} {issue(239)}</p>',
        ))
    lines.extend((
        f'<p>{link(f"{REPOSITORY}/releases/tag/{version}", c["release"])}</p>',
        f'<a class="source" href="{REPOSITORY}/tree/{version}">{escape(c["source"])}</a>',
        '</section>',
    ))
    return "\n".join(lines)


def update_home(path: Path, language: str) -> None:
    text = path.read_text(encoding="utf-8")
    c = CONTENT[language]
    preview = (
        f'<a class="release" href="changelog.html#{VERSION}">'
        f'<strong>{VERSION}</strong> {c["old_preview"]} ↗</a>'
    )
    text = text.replace("\n" + preview, "").replace(preview, "")
    badge = '<a class="release" href="changelog.html#{}"><strong>{}</strong>'
    for old in (BASE, PREVIOUS):
        if badge.format(old, old) in text:
            text = replace_once(text, badge.format(old, old),
                                badge.format(VERSION, VERSION), path)
    if text.count(badge.format(VERSION, VERSION)) != 1:
        raise ValueError(f"{path}: missing or duplicate release badge")

    intro = '<div class="install-intro">'
    if text.count(intro) != 1:
        raise ValueError(f"{path}: missing install introduction")
    start = text.index(intro)
    paragraph = text.index('<p>', start)
    end = text.index('</p>', paragraph) + len('</p>')
    existing = text[paragraph:end]
    if 'Linux' not in existing:
        raise ValueError(f"{path}: unexpected platform introduction")
    platform = f'<p>{escape(c["platform"])}</p>'
    resources = (
        f'<p class="release-resources">{link(guide_url(language), c["guide"])} · '
        f'{link(f"{REPOSITORY}/releases/tag/{VERSION}", c["release"])}</p>'
    )
    text = text[:paragraph] + platform + text[end:]
    if 'class="release-resources"' not in text:
        text = replace_once(text, platform, platform + "\n" + resources, path)
    if text.count(resources) != 1:
        raise ValueError(f"{path}: invalid release resources")

    replacements = (
        ('void main()', 'fn main()'),
        ('for (auto name in names)', 'for auto name in names'),
        ('int score(string text)', 'fn score(text: string) -&gt; int'),
        ('string greet(Sky sky) =&gt; match (sky)',
         'fn greet(sky: Sky) -&gt; string =&gt; match sky'),
        ('Sky.Night', 'Sky::Night'),
        ('xs.par_map((int x) =&gt; x * x)', 'xs.par_map((x: int) =&gt; x * x)'),
        ('for (auto n in squares)', 'for auto n in squares'),
    )
    for old, new in replacements:
        text = text.replace(old, new)
    path.write_text(text, encoding="utf-8")


def update_log(path: Path, language: str) -> None:
    text = path.read_text(encoding="utf-8")
    latest = CONTENT[language]["latest"]
    for version in (VERSION, PREVIOUS):
        quoted = re.escape(version)
        text = re.sub(
            rf'<a href="#{quoted}">{quoted}(?:<span>[^<]*</span>)?</a>\n?',
            '', text,
        )
        text = re.sub(
            rf'<section id="{quoted}">.*?</section>\n?',
            '', text, flags=re.DOTALL,
        )
    base_nav = f'<a href="#{BASE}">{BASE}</a>'
    text = text.replace(f'<a href="#{BASE}">{BASE}<span>{latest}</span></a>', base_nav)
    nav = "\n".join((
        f'<a href="#{VERSION}">{VERSION}<span>{latest}</span></a>',
        f'<a href="#{PREVIOUS}">{PREVIOUS}</a>',
        base_nav,
    ))
    text = replace_once(text, base_nav, nav, path)
    base_section = f'<section id="{BASE}">'
    sections = "\n".join((release_section(language, VERSION),
                           release_section(language, PREVIOUS), base_section))
    text = replace_once(text, base_section, sections, path)
    for version in (VERSION, PREVIOUS, BASE):
        if text.count(f'<section id="{version}">') != 1:
            raise ValueError(f"{path}: inconsistent {version} section")
        if text.count(f'<a href="#{version}">') != 1:
            raise ValueError(f"{path}: inconsistent {version} navigation")
    path.write_text(text, encoding="utf-8")


def update_guide(path: Path, language: str) -> None:
    text = path.read_text(encoding="utf-8")
    c = CONTENT[language]
    text = text.replace('installing on Linux, macOS, and Windows', 'installing on Linux')
    text = text.replace(' (Apple Clang 17+ on macOS)', '')
    text = text.replace('（macOS は Apple Clang 17 以上）', '')
    text = re.sub(r'<tr><td>(?:macOS|Windows)</td>[^\n]*?</tr>\n?', '', text)
    text = re.sub(
        r'<p>(?:Open a terminal \(on Windows,[^\n]*|ターミナル（Windows[^\n]*)</p>',
        lambda _: f'<p>{escape(c["terminal"])}</p>', text,
    )
    text = re.sub(
        r'<ul>\s*<li><strong>macOS[^\n]*?</li>\s*'
        r'<li><strong>Windows[^\n]*?</li>\s*</ul>',
        lambda _: (f'<div class="note release-platform"><p>{escape(c["platform"])}</p>'
                   f'<p>{link(guide_url(language), c["guide"])}</p></div>'),
        text,
    )
    text = text.replace(' (hello.exe on Windows)', '')
    text = text.replace('（Windows は hello.exe）', '')
    text = re.sub(r'\nbrew install glfw pkgconf[ \t]+# macOS(?=</code></pre>)', '', text)
    if 'class="note release-platform"' not in text:
        raise ValueError(f"{path}: missing Linux installation notice")
    path.write_text(text, encoding="utf-8")


def update_reference_pages(directory: Path) -> None:
    replacements = {
        "tools.html": (
            (' (<code>hello.exe</code> on Windows)', ''),
            ('（Windows は <code>hello.exe</code>）', ''),
        ),
        "stdlib.html": (
            ('Inserted separators are <code>/</code> on Linux and macOS and <code>\\</code> on Windows.',
             'Inserted separators on Linux are <code>/</code>.'),
            ('新たに挿入する区切りは Linux と macOS では <code>/</code>、Windows では <code>\\</code> です。',
             'Linux で新たに挿入する区切りは <code>/</code> です。'),
            (' Windows exit codes retain all 32 bits.', ''),
            ('、Windows の終了コードは符号なし32ビット値を <code>i64</code> で返します。', 'です。'),
            (', macOS: <code>brew install glfw pkgconf</code>', ''),
            ('、macOS: <code>brew install glfw pkgconf</code>', ''),
        ),
        "vulkan.html": (
            (' For MoltenVK portability extensions, see the triangle example.', ''),
            ('MoltenVK の portability 拡張を含む処理は三角形サンプルにあります。', ''),
        ),
    }
    for name, pairs in replacements.items():
        path = directory / name
        text = path.read_text(encoding="utf-8")
        for old, new in pairs:
            text = text.replace(old, new)
        if name == 'stdlib.html':
            text = re.sub(r' On Windows, supply a <code>\.exe</code> file\.[^\n]*?</a>\.', '', text)
            text = re.sub(r'Windows では <code>\.exe</code> を指定します。[^\n]*?</a>に従います。', '', text)
        path.write_text(text, encoding="utf-8")


def update_language(directory: Path, language: str) -> None:
    update_home(directory / 'index.html', language)
    update_log(directory / 'changelog.html', language)
    update_guide(directory / 'guide.html', language)
    update_reference_pages(directory)
    update_documents(directory, language, VERSION, REPOSITORY, guide_url(language))


def build(source: Path, destination: Path) -> None:
    source = source.resolve()
    destination = destination.resolve()
    if source == destination or source in destination.parents:
        raise ValueError('The output directory must be outside the source site')
    shutil.copytree(source, destination)
    update_language(destination, 'en')
    update_language(destination / 'ja', 'ja')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=Path('site'))
    parser.add_argument('--output', type=Path, default=Path('_site'))
    args = parser.parse_args()
    build(args.source, args.output)
    print(f'Generated {VERSION} release pages in {args.output}')
