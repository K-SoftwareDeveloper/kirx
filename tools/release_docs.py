"""日英の既存ドキュメントに、正式版の構文と実装済み機能を反映する。"""

from __future__ import annotations

from html import escape
from pathlib import Path
import re


def code(source: str, language: str = 'ks') -> str:
    return f'<pre><code class="{language}">{escape(source.strip(), quote=False)}</code></pre>'


def paragraph(body: str, content: str) -> str:
    result, count = re.subn(r'<p>.*?</p>', lambda _: f'<p>{content}</p>', body,
                            count=1, flags=re.DOTALL)
    if count != 1:
        raise ValueError('Expected a paragraph in the documentation section')
    return result


def append_block(body: str, key: str, content: str) -> str:
    # 新しい見出しは既存の見出しの後ろへ置く。ガイドのクイズとページ移動は末尾に残す。
    start = f'<!-- release-doc:{key} -->'
    end = f'<!-- /release-doc:{key} -->'
    block = f'{start}\n{content.strip()}\n{end}'
    if start in body:
        if body.count(start) != 1 or body.count(end) != 1:
            raise ValueError(f'Invalid generated documentation block: {key}')
        before, rest = body.split(start, 1)
        _, after = rest.split(end, 1)
        return before + block + after
    marker = '<aside class="quiz">'
    if marker in body:
        return body.replace(marker, block + '\n\n' + marker, 1)
    return body.rstrip() + '\n' + block + '\n'


def replace_example(body: str, prefix: str, source: str) -> str:
    pattern = r'<pre><code class="ks">' + re.escape(prefix) + r'.*?</code></pre>'
    result, count = re.subn(pattern, lambda _: code(source), body, count=1, flags=re.DOTALL)
    if not count:
        raise ValueError(f'Missing KIRX example beginning with {prefix!r}')
    return result


def replace_pairs(text: str, pairs) -> str:
    for old, new in pairs:
        text = text.replace(old, new)
    return text


def modern_examples(body: str) -> str:
    # KIRX の例だけを対象にする。C++ の宣言、シェル出力、API のシグネチャは保持する。
    pairs = (
        ('void main()', 'fn main()'),
        ('int main()', 'fn main() -&gt; int'),
        ('int area(int width, int height)', 'fn area(width: int, height: int) -&gt; int'),
        ('bool is_even(int n)', 'fn is_even(n: int) -&gt; bool'),
        ('void greet(string name, int times = 1)', 'fn greet(name: string, times: int = 1)'),
        ('void greet(string name)', 'fn greet(name: string)'),
        ('void add_bonus(ref int score, int bonus)', 'fn add_bonus(ref int score, bonus: int)'),
        ('int add(int a, int b)', 'fn add(a: int, b: int) -&gt; int'),
        ('int square(int x)', 'fn square(x: int) -&gt; int'),
        ('int answer()', 'fn answer() -&gt; int'),
        ('void connect(string host, int port = 80, bool tls = false)',
         'fn connect(host: string, port: int = 80, tls: bool = false)'),
        ('string describe(int x)', 'fn describe(x: int) -&gt; string'),
        ('string describe(string s)', 'fn describe(s: string) -&gt; string'),
        ('void add_twice(ref List&lt;int&gt; xs, int v)', 'fn add_twice(ref List&lt;int&gt; xs, v: int)'),
        ('f64 area(Shape s)', 'fn area(s: Shape) -&gt; f64'),
        ('int eval(Expr e)', 'fn eval(e: Expr) -&gt; int'),
        ('string? find_user(int id)', 'fn find_user(id: int) -&gt; string?'),
        ('int? first_even_doubled(List&lt;int&gt; xs)',
         'fn first_even_doubled(xs: List&lt;int&gt;) -&gt; int?'),
        ('Result&lt;int, string&gt; parse_age(string text)',
         'fn parse_age(text: string) -&gt; Result&lt;int, string&gt;'),
        ('Result&lt;int, string&gt; total_age(string a, string b)',
         'fn total_age(a: string, b: string) -&gt; Result&lt;int, string&gt;'),
        ('Result&lt;int, string&gt; load_port(string path)',
         'fn load_port(path: string) -&gt; Result&lt;int, string&gt;'),
        ('int apply(fn(int) -&gt; int f, int x)', 'fn apply(f: fn(int) -&gt; int, x: int) -&gt; int'),
        ('(int, int) div_mod(int a, int b)', 'fn div_mod(a: int, b: int) -&gt; (int, int)'),
        ('void take(Token t)', 'fn take(t: Token)'),
        ('void test_', 'fn test_'),
        ('(int x) =&gt;', '(x: int) =&gt;'),
        ('(int x) { total += x; }', '(x: int) { total += x; }'),
        ('Shape.Circle(', 'Shape::Circle('),
        ('Shape.Rect(', 'Shape::Rect('),
        ('Shape.Dot', 'Shape::Dot'),
        ('Color.Green', 'Color::Green'),
        ('Expr.Add(', 'Expr::Add('),
        ('Expr.Num(', 'Expr::Num('),
        ('Expr.Mul(', 'Expr::Mul('),
        ('Vec2.count_axes()', 'Vec2::count_axes()'),
        ('Counter.add()', 'Counter::add()'),
        ('Counter.total', 'Counter::total'),
        ('int dist2() const =&gt; x * x + y * y;', 'const fn dist2() -&gt; int =&gt; .x * .x + .y * .y;'),
    )

    def convert(match):
        source = replace_pairs(match.group(1), pairs)
        source = re.sub(r'\bfor \((auto [A-Za-z_]\w* in [^()\n]+)\) \{',
                        r'for \1 {', source)
        source = re.sub(r'\b(if|while|match) \(([^()\n]+)\) \{', r'\1 \2 {', source)
        return '<pre><code class="ks">' + source + '</code></pre>'

    return re.sub(r'<pre><code class="ks">(.*?)</code></pre>', convert, body, flags=re.DOTALL)


PLAYER = '''class Player {
    string name;
    int hp = 100;
};

impl Player {
    pub init(.name);
    pub const fn health() -> int => .hp;
    pub const fn alive() -> bool => .hp > 0;
};

impl Player.combat {
    pub fn damage(amount: int) {
        .hp -= amount;
    }
};

fn main() {
    Player p = Player("Kiki");
    Player same = p;
    same.combat.damage(30);
    println(p.health());
    println(p.alive());
}'''

VECTOR = '''pub struct Vec2 {
    f64 x;
    f64 y;
};

pub fn dot(a: Vec2, b: Vec2) -> f64 => a.x * b.x + a.y * b.y;'''

VECTOR_MAIN = '''import geometry::vec as geo;

fn main() {
    geo::Vec2 v = geo::Vec2{1.0, 2.0};
    println(geo::dot(v, v));
}'''

ASYNC = '''import std.thread;

fn main() {
    thread.scope((scope) {
        auto answer = async scope { return 40; };
        println(await answer + 2);
    });
}'''


class Documents:
    def __init__(self, language: str, version: str, repository: str, migration: str):
        self.ja = language == 'ja'
        self.version = version
        self.repository = repository
        self.source = f'{repository}/blob/{version}'
        self.migration = migration

    def t(self, ja: str, en: str) -> str:
        return ja if self.ja else en

    def link(self, path: str, label: str) -> str:
        return f'<a href="{escape(self.source + "/" + path, quote=True)}">{escape(label)}</a>'

    def note(self) -> str:
        title = self.t('構文の移行ガイド', 'Syntax migration guide')
        return (
            f'<div class="note"><b>KIRX {escape(self.version)}</b><p>'
            + self.t('このページは正式版の仕様に合わせています。',
                     'This page follows the stable release. ')
            + f'<a href="{escape(self.migration, quote=True)}">{title} ↗</a> · '
            + f'<a href="changelog.html#{self.version}">'
            + self.t('変更履歴', 'Release notes') + '</a></p></div>'
        )

    def controls(self) -> str:
        return self.t(
            '<code>if</code>、<code>while</code>、範囲を使う <code>for</code> は、本体を <code>{ }</code> で囲むと丸カッコを省略できます。<code>match</code> の対象式も直接書けます。C 形式の <code>for</code> と <code>if (ready) run();</code> のような単文形式では丸カッコが必要です。',
            'With a block body, parentheses are optional for <code>if</code>, <code>while</code> and range-based <code>for</code>. The subject of <code>match</code> can also be written directly. Keep parentheses for C-style <code>for</code> and single statements such as <code>if (ready) run();</code>.')

    def functions(self) -> str:
        return self.t(
            '関数は処理に名前を付け、何度でも呼び出せるようにしたものです。<code>fn add(a: int, b: int) -&gt; int</code> のように、値引数は名前の後に型を書きます。戻り値の型を省略すると <code>void</code> になります。式だけの関数は <code>=&gt; 式;</code> で終えます。',
            'A function gives a reusable operation a name. In <code>fn add(a: int, b: int) -&gt; int</code>, each value parameter has a name followed by its type. Omitting the return type selects <code>void</code>. End an expression body with <code>=&gt; expression;</code>.')

    def compatibility(self) -> str:
        return '<div class="note"><b>' + self.t('以前のコードを読むとき', 'Reading existing code') + '</b><p>' + self.t(
            '<code>int add(int a, int b)</code> という従来の宣言も使えます。同じファイルの中で新旧の関数宣言を併用できます。変数は <code>int score = 10;</code>、参照引数は <code>ref int score</code> や <code>const ref int score</code> と書きます。文末のセミコロンも必要です。',
            'The existing <code>int add(int a, int b)</code> declaration remains valid alongside new declarations in the same file. Keep variable declarations such as <code>int score = 10;</code>, reference parameters such as <code>ref int score</code> and <code>const ref int score</code>, and statement semicolons.') + '</p></div>'

    def test_intro(self) -> str:
        return self.t(
            '<code>test_</code> で始まる、引数がなく値を返さないトップレベル関数を <code>kirx test</code> が実行します。<code>main</code> は不要です。<code>import std.test;</code> でアサーションを使えます。失敗するとそのテストが panic します。<a href="tools.html#test">テストの実行方法</a>も参照してください。',
            '<code>kirx test</code> discovers top-level functions whose names start with <code>test_</code>, take no arguments and return no value. No <code>main</code> is required. Import <code>std.test</code> for assertions. A failed assertion panics in that test. See <a href="tools.html#test">running tests</a>.')

    def modules(self, reference: bool) -> str:
        intro = self.t(
            '<code>src/geometry/vec.kirx</code> は <code>geometry::vec</code> として読み込めます。別のモジュールに公開する型や関数には <code>pub</code> を付けます。',
            'Import <code>src/geometry/vec.kirx</code> as <code>geometry::vec</code>. Mark types and functions with <code>pub</code> to expose them to other modules.')
        explanation = self.t(
            '<code>as geo</code> はモジュールに別名を付けます。<code>geo::dot</code> はモジュールの関数、<code>v.x</code> は値のフィールドです。別名を付けなければ <code>vec::dot</code> と書けます。',
            '<code>as geo</code> gives the module a local alias. <code>geo::dot</code> names a module function and <code>v.x</code> reads an instance field. Without the alias, use <code>vec::dot</code>.')
        selective = self.t(
            '必要な名前だけを取り込むと、接頭辞を省略できます。',
            'Select individual names to use them without a prefix.')
        parts = self.t(
            '同じモジュールの実装を複数ファイルに分ける場合は、親ファイルに <code>part</code> を書きます。以下は <code>player/combat.kirx</code> が存在する場合の例です。',
            'To split one module across files, add a <code>part</code> declaration to the parent file. This example assumes that <code>player/combat.kirx</code> exists.')
        result = self.t('実行結果', 'Output')
        lines = [
            f'<p>{intro}</p>',
            '<div class="code-title">src/geometry/vec.kirx</div>' + code(VECTOR),
            '<div class="code-title">src/main.kirx</div>' + code(VECTOR_MAIN),
            f'<div class="run-out"><b>{result}</b><samp>5.0</samp></div>',
            f'<p>{explanation}</p>',
            f'<p>{selective}</p>',
            code('import geometry::vec { Vec2, dot };'),
            '<h3>' + self.t('part で実装を分ける', 'Splitting implementations with part') + '</h3>',
            f'<p>{parts}</p>',
            code('part "player/combat.kirx";'),
            '<p>' + self.t(
                '構成ファイル内の選択インポートは、そのファイルの中で有効です。独立したモジュールの読み込みには <code>import</code> を使用します。',
                'Selective imports local to a part are visible within that file. Use <code>import</code> for independent modules.') + '</p>',
        ]
        if reference:
            lines.extend((
                '<ul>',
                '<li>' + self.t('従来の <code>public</code> とドット形式のモジュール名も使えます。非公開の宣言へのアクセスは E0358 になります。',
                               'Existing <code>public</code> declarations and dotted module paths remain valid. Access to a private declaration produces E0358.') + '</li>',
                '<li>' + self.t('<code>import</code> はファイルの先頭に置きます。循環インポートは E0014 になります。',
                               'Place imports at the beginning of the file. Cyclic imports produce E0014.') + '</li>',
                '<li>' + self.t('標準ライブラリには <code>std</code>、同梱グラフィックスには <code>gfx</code> を使います。依存パッケージの入口は <code>src/lib.kirx</code> です。',
                               'Use <code>std</code> for the standard library and <code>gfx</code> for bundled graphics. A dependency package exposes <code>src/lib.kirx</code>.') + '</li>',
                '</ul>',
            ))
        return '\n'.join(lines)

    def guide(self, section: str, body: str) -> str:
        body = modern_examples(body)
        if section == 'about':
            description = self.t(
                'モジュールを <code>import</code> で読み込み、同じモジュールの実装は <code>part</code> で分割できます',
                'Use <code>import</code> for modules and <code>part</code> to split an implementation across files')
            body = re.sub(r'<td>(?:(?!</td>).)*(?:self-contained module|1 つのモジュール)(?:(?!</td>).)*</td>',
                          lambda _: '<td>' + description + '</td>', body)
            body = append_block(body, 'guide-version', self.note())
        elif section == 'need':
            body = append_block(body, 'linux-requirements', '<p>' + self.t(
                '正式サポートは Linux のみです。配布バイナリを使う場合は x86_64 と互換性のある glibc、libstdc++ が必要です。KIRX プログラムのビルドには Clang 19 以上または GCC 14 以上を用意してください。',
                'Linux is the officially supported platform. The distributed x86_64 binary requires compatible glibc and libstdc++ libraries. Use Clang 19 or GCC 14 or newer to build KIRX programs.') + '</p>')
        elif section == 'install':
            body = body.replace('git clone https://github.com/K-SoftwareDeveloper/kirx.git',
                                f'git clone --branch {self.version} https://github.com/K-SoftwareDeveloper/kirx.git')
            setup = self.t(
                'ソースからのビルドには CMake 3.25 以上、Ninja、git、vcpkg が必要です。vcpkg を初めて用意する場合は、CMake の設定前に次を実行します。すでに導入済みなら、そのディレクトリを <code>VCPKG_ROOT</code> に指定してください。',
                'Source builds require CMake 3.25 or newer, Ninja, git and vcpkg. Before configuring CMake, set up vcpkg as shown below, or set <code>VCPKG_ROOT</code> to your existing installation.')
            marker = '<pre><code class="sh">git clone --branch '
            if marker in body and '<!-- release-doc:vcpkg-setup -->' not in body:
                setup_block = ('<!-- release-doc:vcpkg-setup -->\n<p>' + setup + '</p>\n' +
                               code('git clone https://github.com/microsoft/vcpkg.git ~/.local/share/vcpkg\n~/.local/share/vcpkg/bootstrap-vcpkg.sh -disableMetrics\nexport VCPKG_ROOT="$HOME/.local/share/vcpkg"', 'sh') + '\n')
                body = body.replace(marker, setup_block + marker, 1)
            body = append_block(body, 'install-version', '<p>' + self.t(
                'このガイドと同じ版を使いたい場合は、次のようにバージョンを指定できます。',
                'To use the release covered by this guide, select the version explicitly.') + '</p>\n' + code(f'kirx update --version {self.version}\nkirx --version', 'sh'))
        elif section == 'hello':
            entry = self.t(
                '<code>fn main() { … }</code> がプログラムの入口です。<code>fn</code> は関数の宣言を表します。戻り値の型を省略すると値を返しません。終了コードを指定するときは <code>fn main() -&gt; int</code> と書き、<code>return 0;</code> などで返します。',
                '<code>fn main() { … }</code> is the entry point. <code>fn</code> declares a function. Omitting the return type means it returns no value. To provide an exit code, write <code>fn main() -&gt; int</code> and return a value such as <code>return 0;</code>.')
            body = re.sub(r'<li>(?:(?!</li>).)*<code>void main\(\)(?:(?!</li>).)*</li>',
                          lambda _: '<li>' + entry + '</li>', body)
        elif section == 'control':
            body = append_block(body, 'control-syntax', '<p>' + self.controls() + '</p>')
        elif section == 'functions':
            body = paragraph(body, self.functions())
            body = append_block(body, 'function-compatibility', self.compatibility())
        elif section == 'collections':
            body = append_block(body, 'typed-lambda', '<p>' + self.t(
                'ラムダの引数型を明示するときは <code>(x: int) =&gt; x * 2</code> と書けます。型が推論できる場合は <code>(x) =&gt; x * 2</code> も使えます。',
                'Write <code>(x: int) =&gt; x * 2</code> to specify the parameter type. When inference is possible, <code>(x) =&gt; x * 2</code> works too.') + '</p>')
        elif section == 'struct-class':
            body = replace_example(body, 'class Player {', PLAYER)
            body = body.replace('<code>public</code>', '<code>pub</code>')
            body = append_block(body, 'player-impl', '<h3>' + self.t('impl で処理を整理する', 'Organizing methods with impl') + '</h3>\n<p>' + self.t(
                '<code>init(.name)</code> は引数の値を同名フィールドに保存します。先頭の <code>.</code> は現在のインスタンスです。<code>impl Player.combat</code> は戦闘操作をまとめる名前付きグループです。<code>same</code> と <code>p</code> は同じ実体なので、30 のダメージを受けると残り HP は 70 になります。',
                '<code>init(.name)</code> initializes the field with the argument of the same name. A leading <code>.</code> refers to the current instance. <code>impl Player.combat</code> groups combat operations. Because <code>same</code> and <code>p</code> share an instance, dealing 30 damage leaves 70 HP.') + '</p>')
        elif section == 'null':
            body = body.replace('if (int v = a) { … }', 'if int v = a { … }')
        elif section == 'enum':
            body = append_block(body, 'enum-access', '<p>' + self.t(
                '列挙値は <code>Shape::Circle(1.0)</code> と書きます。<code>::</code> は型やモジュールの名前を指定する記号です。値のフィールドやメソッドには <code>.</code> を使います。',
                'Use <code>Shape::Circle(1.0)</code> for an enum case. The <code>::</code> separator qualifies names on types and modules. Use <code>.</code> for fields and methods on a value.') + '</p>')
        elif section == 'project':
            marker = '<!-- release-doc:project-modules -->'
            if marker not in body:
                before, quiz = body.split('<aside class="quiz">', 1)
                start = re.search(r'<p>(?:(?!</p>).)*src/geometry/vec\.kirx(?:(?!</p>).)*</p>', before, re.DOTALL)
                if not start:
                    raise ValueError('Missing project module introduction')
                tail = before.rfind('<p>')
                if tail <= start.start() or 'kirx build' not in before[tail:]:
                    raise ValueError('Missing project build paragraph')
                before = before[:start.start()] + marker + '\n' + self.modules(False) + '\n' + before[tail:]
                answer = self.t(
                    '<code>import geometry::vec;</code> と書きます。別名を付ける場合は <code>import geometry::vec as geo;</code> です。',
                    'Write <code>import geometry::vec;</code>. To give it an alias, write <code>import geometry::vec as geo;</code>.')
                quiz = re.sub(r'(<details><summary>.*?</summary>)<p>.*?</p>',
                              lambda m: m.group(1) + '<p>' + answer + '</p>', quiz, count=1, flags=re.DOTALL)
                body = before + '<aside class="quiz">' + quiz
        elif section == 'test':
            body = paragraph(body, self.test_intro())
        elif section == 'parallel':
            body = append_block(body, 'guide-async', '<h3>async / await</h3>\n<p>' + self.t(
                'スコープ内で処理を開始し、結果が必要になったところで <code>await</code> を使います。この例の結果は 42 です。',
                'Start work in the scope and use <code>await</code> when the result is needed. This example prints 42.') + '</p>\n' + code(ASYNC) + '\n<p><a href="stdlib.html#thread">std.thread ↗</a></p>')
        elif section == 'window':
            body = append_block(body, 'guide-vulkan', '<p>' + self.t(
                'ウィンドウ付きの三角形サンプルでは、プロジェクト内でシェーダーを準備します。必要な環境と画面なしで描画する例は <a href="vulkan.html#setup">Vulkan ガイド</a>で確認できます。',
                'Prepare the shaders in the windowed triangle project. The <a href="vulkan.html#setup">Vulkan guide</a> covers setup and the offscreen example.') + '</p>\n' + code('cd examples/gfx/triangle\nsh shaders/build.sh\nkirx run', 'sh'))
        elif section == 'next':
            body = body.replace('<code>void main()</code>', '<code>fn main()</code>')
        return body

    def reference(self, section: str, body: str) -> str:
        body = modern_examples(body)
        if section in ('lexical', 'functions'):
            body = body.replace('void main()', 'fn main()').replace('int main()', 'fn main() -&gt; int')
        if section == 'lexical':
            body = append_block(body, 'reference-version', self.note())
        elif section == 'operators':
            body = append_block(body, 'qualified-names', '<h3>' + self.t('名前の指定とメンバーアクセス', 'Qualified names and member access') + '</h3>\n<p>' + self.t(
                'モジュールの関数は <code>geo::dot(a, b)</code>、型の静的メンバーは <code>Counter::total</code>、列挙値は <code>State::Ready</code> と書けます。インスタンスの操作は <code>player.health()</code> です。メソッド内では <code>.hp</code> で自身のフィールドを参照できます。',
                'Use <code>geo::dot(a, b)</code> for module functions, <code>Counter::total</code> for static members and <code>State::Ready</code> for enum cases. Call instance methods as <code>player.health()</code>. A method can access its own field with <code>.hp</code>.') + '</p>')
        elif section == 'control':
            condition = self.t('通常の条件式には <code>bool</code> を使います。', 'Ordinary conditions must have type <code>bool</code>. ')
            body = paragraph(body, condition + self.controls())
            body = re.sub(r'<li><strong>波カッコの必須</strong>.*?</li>\n?', '', body)
            body = re.sub(r'<li>(?:(?!</li>).)*Braces <code>\{ \}</code> are always required\.(?:(?!</li>).)*</li>', '', body)
        elif section == 'functions':
            body = paragraph(body, self.functions())
            body = body.replace('<td><code>T x</code></td>', '<td><code>x: T</code> / <code>T x</code></td>')
            body = append_block(body, 'reference-functions', self.compatibility() + '\n' + code('''fn increase(ref int value, amount: int = 1) {
    value += amount;
}

fn read_value(const ref int value) -> int => value;

fn main() {
    int score = 10;
    increase(ref score, amount: 5);
    println(read_value(score));
}'''))
        elif section == 'struct':
            body = body.replace('Vec2.count_axes()', 'Vec2::count_axes()')
            body = append_block(body, 'struct-init', '<h3>impl / init</h3>\n<p>' + self.t(
                '構造体にも <code>impl</code> と <code>init</code> を定義できます。初期化ブロックではすべての分岐で必須フィールドを設定します。初期化前のフィールド読み取りやインスタンスメソッド呼び出しは診断されます。',
                'Structures support <code>impl</code> and <code>init</code>. Initialize required fields on every branch. Reading an uninitialized field or calling an instance method before initialization is complete produces a diagnostic.') + '</p>\n' + code('''struct Box<T> {
    private T value;
};

impl Box<T> {
    pub init(.value);
    pub const fn get() -> T => .value;
};

fn main() {
    auto box = Box("kirx");
    println(box.get());
}'''))
        elif section == 'class':
            body = body.replace('<td><code>public</code></td>', '<td><code>pub</code> / <code>public</code></td>')
            body = body.replace('クラス名.メンバ名', 'クラス名::メンバ名').replace('Class.member', 'Class::member')
            body = append_block(body, 'class-impl', '<h3>impl / init / drop</h3>\n<p>' + self.t(
                'フィールドは型に、操作は <code>impl</code> にまとめられます。<code>init</code> のフィールド引数は対応するフィールドの型を使います。デフォルト引数や名前付き引数を利用できます。<code>drop</code> は破棄時の処理を定義します。最後の強参照がなくなると実行されます。',
                'Declare fields in the type and methods in <code>impl</code>. Field parameters in <code>init</code> use the corresponding field types and support default and named arguments. <code>drop</code> defines cleanup when the last strong reference is released.') + '</p>\n' + code('''class Enemy {
    string name;
    int hp = 10;
};

impl Enemy {
    pub init(.name, .hp = 50);
    pub const fn health() -> int => .hp;

    drop {
        println("drop {.name}");
    }
};

fn main() {
    Enemy boss = Enemy("Dragon", hp: 1000);
    println(boss.health());
}''') + '\n<h3>' + self.t('名前付き実装', 'Named implementations') + '</h3>\n<p>' + self.t(
                '<code>impl Player.combat</code> のように操作をグループ化できます。グループ名は同じ型のフィールドと重複できません。呼び出し方は <a href="guide.html#struct-class">Player の実例</a>を参照してください。',
                'Group related operations with declarations such as <code>impl Player.combat</code>. A group name must not conflict with a field on that type. See the <a href="guide.html#struct-class">Player example</a>.') + '</p>')
        elif section == 'interface':
            body = append_block(body, 'interface-impl', '<h3>impl … as …</h3>\n<p>' + self.t(
                'インターフェースの実装を型定義から分離できます。ここでは <code>Readable</code> を受け取る関数に <code>Counter</code> を渡します。',
                'An interface implementation can be separate from the type declaration. Here a function accepting <code>Readable</code> receives a <code>Counter</code>.') + '</p>\n' + code('''interface Readable {
    const fn read() -> int;
};

class Counter {
    int value = 12;
};

impl Counter as Readable {
    const fn read() -> int => .value;
};

fn get_value(obj: Readable) -> int => obj.read();

fn main() {
    println(get_value(Counter()));
}'''))
        elif section == 'enum':
            body = replace_pairs(body, (('型名.ケース名', '型名::ケース名'), ('Type.Case', 'Type::Case'),
                                        ('Color.Red', 'Color::Red'), ('Shape.Rect(', 'Shape::Rect(')))
        elif section == 'match':
            body = body.replace('Shape.Circle(r)', 'Shape::Circle(r)')
        elif section == 'generics':
            updated = self.t(
                'ジェネリックな <code>class</code> の継承、インターフェースへの変換、型引数ごとの静的フィールドを利用できます。',
                'Generic classes support inheritance and conversion to interfaces. Static fields are distinct for each specialization.')
            body = re.sub(r'<li>(?:(?!</li>).)*(?:ジェネリック型の継承|inheritance, static members)(?:(?!</li>).)*</li>',
                          lambda _: '<li>' + updated + '</li>', body, flags=re.DOTALL)
            body = append_block(body, 'generic-impl', '<h3>' + self.t('型引数と静的メンバー', 'Type arguments and static members') + '</h3>\n<p>' + updated + '</p>\n' + code('''struct Box<T> {
    static int count = 0;
};

fn main() {
    Box<int>::count = 7;
    Box<bool>::count = 2;
    println(Box<int>::count);
    println(Box<bool>::count);
}''') + '\n<p>' + self.t('上の例では 7 と 2 が別々に表示されます。ジェネリック型のメソッドも <code>impl Container&lt;T&gt;</code> にまとめられます。',
                'The example prints 7 and 2 separately. Generic methods can be grouped in <code>impl Container&lt;T&gt;</code>.') + '</p>\n<p>' + self.link('tests/cases/generic_records_dispatch.kirx', self.t('継承と静的フィールドの実例', 'Inheritance and static field example')) + '</p>')
        elif section == 'lambda':
            body = body.replace('(int x) =&gt; x * 2', '(x: int) =&gt; x * 2')
            body = body.replace('(string m) { println(m); }', '(m: string) { println(m); }')
        elif section == 'modules':
            header, separator, _ = body.partition('</h2>')
            if not separator:
                raise ValueError('Missing module heading')
            body = header + separator + '\n' + self.modules(True) + '\n'
        elif section == 'unique':
            body = re.sub(r'（使える操作は <code>len</code>.*?に限られます）', '', body)
            body = re.sub(r'\s*\((?:only |the only )?(?:<code>len</code>)[^\n]*?\)', '', body, flags=re.IGNORECASE)
            body = append_block(body, 'unique-capacity', '<p>' + self.t(
                '<code>List</code> に格納したコピー不可の要素も、<code>clear_keep_capacity()</code> で破棄しながら容量を保持できます。',
                '<code>clear_keep_capacity()</code> destroys non-copyable elements stored in a list while retaining its capacity.') + '</p>')
        elif section == 'memory':
            body = append_block(body, 'memory-views', '<h3>Slice / Span / noalloc</h3>\n<p>' + self.t(
                'リストや固定長配列の一部分を扱うときは、読み取り専用の <code>Slice&lt;T&gt;</code> と書き換え可能な <code>Span&lt;T&gt;</code> を使えます。<a href="stdlib.html#list">範囲の扱いと使用例</a>を参照してください。',
                'Use a read-only <code>Slice&lt;T&gt;</code> or writable <code>Span&lt;T&gt;</code> for a range of a list or fixed-size array. See <a href="stdlib.html#list">range operations and examples</a>.') + '</p>\n<p>' + self.t(
                '動的なメモリ確保を避けたい処理には <code>noalloc</code> を指定し、コンパイラの検査を利用できます。',
                'Use <code>noalloc</code> to request compiler checks for operations that may allocate dynamically.') + '</p>\n' + code('''struct Body {
    int position;

    void step(int speed) noalloc {
        position += speed;
    }
};''') + '\n<p>' + self.link('tests/cases/noalloc.kirx', self.t('更新ループの実例', 'Update loop example')) + '</p>')
        elif section == 'threads':
            body = append_block(body, 'reference-async', '<h3>async / await</h3>\n<p>' + self.t(
                '<code>async scope { … }</code> はスコープに属するタスクを作ります。<code>await</code> は完了を待って結果を取り出します。タスクの起動と待機は <code>thread.scope</code> の内側で行います。',
                '<code>async scope { … }</code> creates a task belonging to a scope. <code>await</code> waits for completion and retrieves its result. Start and await these tasks within <code>thread.scope</code>.') + '</p>\n' + code(ASYNC) + '\n<p><a href="stdlib.html#thread">std.thread ↗</a></p>')
        elif section == 'cpp':
            body = append_block(body, 'cpp-tools', '<h3>import-cpp / export-cpp</h3>\n<p>' + self.t(
                '<code>kirx import-cpp</code> は対応するヘッダの宣言を取り込みます。具体的な型を指定したテンプレートの取り込みにも対応します。<code>kirx export-cpp</code> では KIRX のコードを C++ 側で利用するためのファイルを生成できます。<a href="tools.html#bindgen">コマンド例</a>を参照してください。',
                '<code>kirx import-cpp</code> imports supported declarations from headers, including supported templates with concrete type arguments. <code>kirx export-cpp</code> generates files for using KIRX code from C++. See <a href="tools.html#bindgen">command examples</a>.') + '</p>')
        elif section == 'not-yet':
            body = re.sub(r'<li>(?:(?!</li>).)*(?:<code>async</code>|<code>await</code>|C\+\+|コマンドライン引数|command.line arguments)(?:(?!</li>).)*</li>\s*',
                          '', body, flags=re.DOTALL | re.IGNORECASE)
            body = paragraph(body, self.t(
                '以下は現在の構文で利用できない機能です。バージョンごとの変更点は <a href="changelog.html">変更履歴</a>に掲載しています。',
                'The following features are unavailable in the current syntax. See the <a href="changelog.html">release notes</a> for changes by version.'))
        return body

    def library(self, section: str, body: str) -> str:
        if section in ('test', 'process', 'thread', 'parallel', 'gfx-glfw', 'gfx-vulkan'):
            body = modern_examples(body)
        if section == 'overview':
            body = append_block(body, 'library-version', self.note() + '\n<p>' + self.t(
                'ゲーム向けのデータ処理には <a href="#list">リストの容量管理とビュー</a>、<a href="#parallel">SIMD</a>、<a href="#thread">非同期タスク</a>も利用できます。',
                'For game workloads, explore <a href="#list">list capacity and views</a>, <a href="#parallel">SIMD</a> and <a href="#thread">asynchronous tasks</a>.') + '</p>')
        elif section == 'list':
            body = append_block(body, 'list-capacity', '<h3>capacity / reserve / clear_keep_capacity</h3>\n<p>' + self.t(
                '<code>len</code> は現在の要素数、<code>capacity</code> は確保済みの容量です。<code>reserve(n)</code> は容量を確保し、成功すると <code>true</code> を返します。負の値は <code>false</code> になります。<code>clear_keep_capacity()</code> は要素を破棄して容量を保持し、<code>clear()</code> は容量も解放します。',
                '<code>len</code> is the current element count and <code>capacity</code> is the allocated capacity. <code>reserve(n)</code> returns <code>true</code> on success and <code>false</code> for a negative size. <code>clear_keep_capacity()</code> removes elements while retaining capacity. <code>clear()</code> also releases capacity.') + '</p>\n' + code('''List<int> xs = [];
println(xs.reserve(64));
xs.push(42);
const auto saved = xs;
xs.clear_keep_capacity();
println(xs.len);
println(xs.capacity >= 64);
println(saved[0]);''') + '\n<div class="run-out"><b>' + self.t('実行結果', 'Output') + '</b><samp>true\n0\ntrue\n42</samp></div>')
            body = append_block(body, 'list-views', '<h3>with_slice / with_span</h3>\n<p>' + self.t(
                '開始位置と要素数を指定し、コールバックの中で範囲を扱います。<code>Slice&lt;T&gt;</code> は読み取り専用、<code>Span&lt;T&gt;</code> は書き換え可能です。範囲が不正な場合は <code>false</code> を返します。ビューをコールバックの外に持ち出すことはできません。',
                'Pass a starting index and element count to work with a range in a callback. <code>Slice&lt;T&gt;</code> is read-only and <code>Span&lt;T&gt;</code> permits writes. Invalid ranges return <code>false</code>. A view cannot escape the callback.') + '</p>\n' + code('''List<int> xs = [1, 2, 3, 4];
auto saved = xs;
xs.with_span(1, 2, (s) {
    s[0] *= 2;
});
xs.with_slice(1, 2, (s) {
    println(s[0] + s[1]);
});
println(saved[1]);''') + '\n<div class="run-out"><b>' + self.t('実行結果', 'Output') + '</b><samp>7\n2</samp></div>\n<p>' + self.link('tests/cases/views.kirx', self.t('範囲とコピーの動作例', 'Range and copy examples')) + '</p>')
        elif section == 'array':
            body = append_block(body, 'array-views', '<h3>Slice / Span</h3>\n<p>' + self.t(
                '固定長配列でも <a href="#list">with_slice と with_span</a> を利用できます。開始位置は 0 から数えます。',
                'Fixed-size arrays also support <a href="#list">with_slice and with_span</a>. Starting indices are zero-based.') + '</p>\n' + code('''int[4] a = [4, 5, 6, 7];
a.with_span(1, 2, (s) {
    s[1] = 10;
});
println(a[2]);'''))
        elif section == 'test':
            body = paragraph(body, self.test_intro())
        elif section == 'thread':
            body = append_block(body, 'thread-tasks', '<h3>async / await / then</h3>\n<p>' + self.t(
                '<code>async scope</code> または <code>scope.async</code> でタスクを開始します。<code>ready()</code> で完了状態を調べ、<code>await</code> または <code>task.await()</code> で結果を受け取ります。<code>then</code> は完了後の処理をつなぎます。',
                'Start a task with <code>async scope</code> or <code>scope.async</code>. Check completion with <code>ready()</code> and obtain a result with <code>await</code> or <code>task.await()</code>. Chain a continuation with <code>then</code>.') + '</p>\n' + code(ASYNC) + '\n<div class="run-out"><b>' + self.t('実行結果', 'Output') + '</b><samp>42</samp></div>\n<p>' + self.link('tests/cases/threads_async.kirx', self.t('Channel とタスクを組み合わせる例', 'Channels and chained tasks')) + '</p>')
        elif section == 'parallel':
            body = append_block(body, 'stdlib-simd', '<h3>std.simd / f32x4</h3>\n<p>' + self.t(
                '<code>simd.f32x4</code> は 4 個の <code>f32</code> をまとめて扱います。<code>load</code> は指定位置から 4 要素を読み込み、範囲外では <code>null</code> を返します。<code>splat</code> は全レーンに同じ値を設定します。<code>store</code> は書き込みの成否を返します。',
                '<code>simd.f32x4</code> holds four <code>f32</code> values. <code>load</code> reads four elements starting at an index and returns <code>null</code> for an invalid range. <code>splat</code> fills all lanes with one value. <code>store</code> reports whether the write succeeded.') + '</p>\n' + code('''import std.simd;

fn main() {
    List<f32> xs = [2.0, 4.0, 6.0, 8.0];
    auto a = simd.load(xs, 0).unwrap();
    auto b = simd.splat(2.0);
    println(simd.store(ref xs, 0, a * b));
    println(xs[0]);
}''') + '\n<div class="run-out"><b>' + self.t('実行結果', 'Output') + '</b><samp>true\n4.0</samp></div>\n<p>' + self.link('tests/cases/std_simd.kirx', self.t('SIMD の動作例', 'SIMD examples')) + '</p>')
        return body

    def tools(self, section: str, body: str) -> str:
        if section == 'overview':
            body = append_block(body, 'tools-version', self.note() + '\n' + code('kirx --version\nkirx update --check', 'sh'))
        elif section == 'build-run':
            intro = self.t(
                '実験的な LLVM バックエンドは単一ファイルとプロジェクトの両方で利用できます。<code>--llvm</code> には <code>--release</code>、Clang、C++23 コンパイラが必要です。',
                'The experimental LLVM backend supports single files and projects. Using <code>--llvm</code> requires <code>--release</code>, Clang and a C++23 compiler.')
            body = re.sub(r'<p>(?:(?!</p>).)*v0\.3\.6(?:(?!</p>).)*</p>', lambda _: '<p>' + intro + '</p>', body)
            body = append_block(body, 'llvm-options', '<h3>' + self.t('LLVM の設定と単一ファイル', 'LLVM configuration and single files') + '</h3>\n<p>' + intro + '</p>\n' + code('kirx build input.kirx --release --llvm -o program\nkirx run input.kirx --release --llvm', 'sh') + '\n<p>' + self.t(
                '既定では PATH 上の <code>clang</code> を使用します。<code>KIRX_LLVM_CLANG</code> で変更できます。リンクには <code>CXX</code> で選択した C++ コンパイラを使います。単一ファイルのランタイムキャッシュを切り分けるときは <code>KIRX_NO_LLVM_CACHE=1</code> を指定します。一部の C++ 連携機能には制限があります。',
                'The default compiler is <code>clang</code> on PATH. Override it with <code>KIRX_LLVM_CLANG</code>. The C++ compiler selected by <code>CXX</code> performs linking. Set <code>KIRX_NO_LLVM_CACHE=1</code> to investigate single-file runtime caching. Some C++ interoperability features remain limited.') + '</p>')
            body = append_block(body, 'release-optimizations', '<h3>LTO / PGO</h3>\n<p>' + self.t(
                'C++ バックエンドのプロジェクト向け Release ビルドでは、リンク時最適化とプロファイルに基づく最適化を選択できます。通常は無効です。Linux で Clang の LTO を使う場合は lld が必要です。',
                'C++ project release builds support optional link-time optimization and profile-guided optimization. Both are disabled by default. Clang LTO on Linux requires lld.') + '</p>\n' + code('CXX=g++ KIRX_LTO=1 kirx build --release', 'sh') + '\n<p>' + self.t('GCC で PGO を使う場合は学習用の実行を挟みます。<code>game</code> をパッケージ名に置き換えてください。', 'For GCC PGO, run a representative workload between builds. Replace <code>game</code> with your package name.') + '</p>\n' + code('CXX=g++ KIRX_PGO=generate kirx build --release\n./target/release/game\nCXX=g++ KIRX_PGO=use kirx build --release', 'sh') + '\n<p>' + self.link('docs/game-performance.md', self.t('Clang の設定と性能計測', 'Clang configuration and benchmarking')) + '</p>')
        elif section == 'test':
            body = body.replace('void test_', 'fn test_')
            body = append_block(body, 'test-signature', '<p>' + self.test_intro() + '</p>\n' + code('''import std.test;

fn test_add() {
    test.assert_eq(2 + 3, 5);
}'''))
        elif section == 'bindgen':
            body = append_block(body, 'cpp-commands', '<h3>kirx import-cpp / export-cpp</h3>\n<p>' + self.t(
                'C ヘッダの取り込みには <code>bindgen</code> を使います。対応する C++ ヘッダから KIRX の宣言を生成するときは <code>import-cpp</code> を使います。<code>--type</code> で具体的な型を指定できます。',
                'Use <code>bindgen</code> for C headers. Generate KIRX declarations from supported C++ headers with <code>import-cpp</code>. Specify concrete types with <code>--type</code>.') + '</p>\n' + code('kirx import-cpp demo.hpp --type i32 --type f64 -o api.kirx', 'sh') + '\n<p>' + self.t(
                'KIRX のコードを C++ プロジェクトから使う場合は、出力ディレクトリを指定して書き出します。',
                'To use KIRX code in a C++ project, specify an output directory for the generated files.') + '</p>\n' + code('kirx export-cpp lib.kirx -o generated', 'sh') + '\n<p><a href="reference.html#cpp">' + self.t('C++ 連携の規則', 'C++ interoperability rules') + '</a></p>')
        elif section == 'update':
            body = body.replace('v0.3.1', self.version).replace('v0.3.0', self.version)
        elif section == 'env':
            rows = [
                ('VCPKG_ROOT', self.t('vcpkg のルートディレクトリ', 'Root directory of the vcpkg installation')),
                ('KIRX_LLVM_CLANG', self.t('LLVM IR の変換に使う Clang', 'Clang used to compile LLVM IR')),
                ('KIRX_NO_LLVM_CACHE=1', self.t('LLVM のランタイムキャッシュを無効化', 'Disable LLVM runtime caching')),
                ('KIRX_LTO=1', self.t('C++ Release のリンク時最適化', 'C++ release link-time optimization')),
                ('KIRX_PGO=generate', self.t('PGO 用プロファイルを収集', 'Collect PGO profiles')),
                ('KIRX_PGO=use', self.t('収集したプロファイルを適用', 'Use collected profiles')),
                ('KIRX_BUILD_TIMING=1', self.t('ビルド段階ごとの所要時間を記録', 'Record build phase timings')),
            ]
            table = '<h3>' + self.t('ビルドと性能計測', 'Build and performance settings') + '</h3>\n<div class="table wrap-code"><table><thead><tr><th>' + self.t('環境変数', 'Variable') + '</th><th>' + self.t('用途', 'Purpose') + '</th></tr></thead><tbody>'
            table += ''.join(f'<tr><td><code>{escape(name)}</code></td><td>{escape(value)}</td></tr>' for name, value in rows)
            body = append_block(body, 'build-variables', table + '</tbody></table></div>')
        elif section == 'editor':
            body = append_block(body, 'editor-modules', '<h3>' + self.t('分割した実装の編集', 'Editing split implementations') + '</h3>\n<p>' + self.t(
                '言語サーバーは分割した実装ファイルをまたいで補完、定義移動、名前変更を扱えます。VS Code で使用するコンパイラは <code>kirx.path</code> で指定できます。更新後はバージョンを確認して言語サーバーを再起動してください。',
                'The language server supports completion, definition navigation and renaming across implementation files. Configure the compiler in VS Code with <code>kirx.path</code>. Check the version and restart the language server after updating.') + '</p>\n<p>' + self.link('editors/README.md', self.t('エディタ別の導入手順', 'Editor setup instructions')) + '</p>')
        elif section == 'debug':
            body = append_block(body, 'profiling', '<h3>' + self.t('最適化ビルドとフレーム計測', 'Optimized builds and frame profiling') + '</h3>\n<p>' + self.t(
                '最適化したビルドの調査や VS Code でのデバッグは、デバッグガイドを参照してください。C++ 連携側のフレーム計測は <code>-DKIRX_PROFILE=1</code> で有効化します。<code>kirx::rt::profile::save_csv</code> は CPU 区間とメモリ使用量を CSV に出力します。GPU 時間は別途測定します。',
                'See the debugging guide for optimized builds and VS Code debugging. Enable C++ frame instrumentation with <code>-DKIRX_PROFILE=1</code>. Use <code>kirx::rt::profile::save_csv</code> to export CPU intervals and memory usage. Measure GPU time separately.') + '</p>\n<p>' + self.link('docs/debugging.md', self.t('デバッグガイド', 'Debugging guide')) + ' · ' + self.link('docs/game-performance.md', self.t('フレーム計測', 'Frame profiling')) + '</p>')
        return body

    def vulkan(self, section: str, body: str) -> str:
        if section == 'startup':
            body = modern_examples(body)
        if section == 'setup':
            body = body.replace('git clone https://github.com/K-SoftwareDeveloper/kirx.git',
                                f'git clone --branch {self.version} https://github.com/K-SoftwareDeveloper/kirx.git')
            body = append_block(body, 'vulkan-version', self.note() + '\n<p>' + self.t(
                'Linux で動作する Vulkan ドライバ、システムの GLFW、vcpkg、C++23 コンパイラを用意します。ソースビルドには CMake 3.25 以上、Ninja、git を使用します。コンパイラは Clang 19 以上または GCC 14 以上です。',
                'Prepare a working Vulkan driver on Linux, system GLFW, vcpkg and a C++23 compiler. Source builds use CMake 3.25 or newer, Ninja and git. Use Clang 19 or GCC 14 or newer.') + '</p>\n<p>' + self.link('examples/gfx/triangle_raw/README.md', self.t('画面なしで三角形を検証する', 'Verify an offscreen triangle')) + '</p>')
        elif section == 'window':
            body = append_block(body, 'vulkan-reload', '<h3>' + self.t('シェーダーと背景色のホットリロード', 'Shader and background hot reload') + '</h3>\n<p>' + self.t(
                'ウィンドウ付きのサンプルでは、次のコマンドでホットリロードを有効にします。リポジトリのルートから実行してください。',
                'Enable hot reload for the windowed example with the following commands from the repository root.') + '</p>\n' + code('cd examples/gfx/triangle\nsh shaders/build.sh\nKIRX_HOT_RELOAD=1 kirx run', 'sh') + '\n<p>' + self.t(
                'シェーダーを再コンパイルするか、<code>background.rgb</code> を <code>dark</code>、<code>blue</code>、<code>light</code> のいずれかに変更します。250 ms ごとに変更を確認し、読み込みに失敗した場合は直前の描画状態を維持します。KIRX のコードや型を変更した場合は再ビルドと再起動が必要です。',
                'Recompile the shaders or change <code>background.rgb</code> to <code>dark</code>, <code>blue</code> or <code>light</code>. Changes are checked every 250 ms. A failed reload preserves the previous rendering state. Changes to KIRX code or types require a rebuild and restart.') + '</p>')
        elif section == 'coverage':
            body = append_block(body, 'gpu-debug', '<h3>' + self.t('GPU デバッグと既知の問題', 'GPU debugging and known issues') + '</h3>\n<p>' + self.t(
                '三角形サンプルには描画イベントのラベルとパイプライン名があります。RenderDoc でキャプチャーしたフレームのイベントとパイプライン状態を調べられます。検証レイヤーを使う場合は Vulkan SDK の導入を確認してください。',
                'The triangle example includes rendering event labels and pipeline names. Inspect the events and pipeline state of a captured frame in RenderDoc. Check your Vulkan SDK installation when using validation layers.') + '</p>\n<p>' + self.link('docs/game-performance.md', self.t('GPU デバッグの設定', 'GPU debugging setup')) + '</p>\n<ul><li>' + self.t('RenderDoc での実機検証は進行中です。', 'RenderDoc hardware validation is in progress. ') + f'<a href="{self.repository}/issues/222">#222</a></li><li>' + self.t('Vulkan 終了時に報告されたメモリリークを調査しています。', 'A reported memory leak at Vulkan shutdown is under investigation. ') + f'<a href="{self.repository}/issues/239">#239</a></li></ul>')
        return body


def update_documents(directory: Path, language: str, version: str,
                     repository: str, migration: str) -> None:
    if language not in ('ja', 'en'):
        raise ValueError(f'Unsupported documentation language: {language}')
    docs = Documents(language, version, repository, migration)
    pages = {
        'guide.html': (docs.guide, {'about', 'hello', 'functions', 'project', 'test', 'next'}),
        'reference.html': (docs.reference, {'functions', 'class', 'modules', 'generics', 'threads', 'not-yet'}),
        'stdlib.html': (docs.library, {'overview', 'list', 'array', 'thread', 'parallel', 'test'}),
        'tools.html': (docs.tools, {'overview', 'build-run', 'test', 'bindgen', 'update', 'env'}),
        'vulkan.html': (docs.vulkan, {'setup', 'startup', 'window', 'coverage'}),
    }
    sections = re.compile(r'(<section id="([^"]+)">)(.*?)(</section>)', re.DOTALL)
    for filename, (render, required) in pages.items():
        path = directory / filename
        source = path.read_text(encoding='utf-8')
        seen = set()

        def update(match):
            opening, section, body, closing = match.groups()
            if section in seen:
                raise ValueError(f'{path}: duplicate section {section}')
            seen.add(section)
            try:
                return opening + render(section, body) + closing
            except ValueError as error:
                raise ValueError(f'{path}#{section}: {error}') from error

        result = sections.sub(update, source)
        if required - seen:
            raise ValueError(f'{path}: missing sections {sorted(required - seen)}')
        path.write_text(result, encoding='utf-8')
