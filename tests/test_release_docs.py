"""正式版の日英ドキュメントの内容、導線、再生成を検証する。"""

from html.parser import HTMLParser
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
VERSION = 'v0.9.0'
PAGES = ('guide', 'reference', 'stdlib', 'tools', 'vulkan')


class DocumentParser(HTMLParser):
    def __init__(self):
        super().__init__()
        self.ids = []
        self.sections = []
        self.links = []
        self.quizzes = 0
        self.turns = 0

    def handle_starttag(self, tag, attrs):
        attributes = dict(attrs)
        if 'id' in attributes:
            self.ids.append(attributes['id'])
        if tag == 'section':
            self.sections.append(attributes.get('id'))
        if tag == 'a':
            self.links.append(attributes.get('href', ''))
        classes = attributes.get('class', '').split()
        if tag == 'aside' and 'quiz' in classes:
            self.quizzes += 1
        if tag == 'nav' and 'turn' in classes:
            self.turns += 1


def parse(text):
    parser = DocumentParser()
    parser.feed(text)
    parser.close()
    return parser


def section(text, name):
    return text.split(f'<section id="{name}">', 1)[1].split('</section>', 1)[0]


def build(source, output):
    subprocess.run([sys.executable, str(ROOT / 'tools/build_release_site.py'),
                    '--source', str(source), '--output', str(output)], check=True)


class ReleaseDocsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.output = Path(cls.temp.name) / 'published'
        cls.second = Path(cls.temp.name) / 'rebuilt'
        cls.source = ROOT / 'site'
        build(cls.source, cls.output)
        build(cls.output, cls.second)
        cls.languages = ('ja', '')

    def page(self, language, name):
        return (self.output / language / f'{name}.html').read_text(encoding='utf-8')

    def test_tutorial(self):
        for language in self.languages:
            with self.subTest(language=language):
                guide = self.page(language, 'guide')
                parsed = parse(guide)
                self.assertEqual(len(parsed.sections), 22)
                self.assertEqual(parsed.quizzes, 22)
                self.assertEqual(parsed.turns, 22)
                self.assertIn('max="22"', guide)
                for name in ('about', 'hello', 'functions', 'test', 'next'):
                    self.assertNotIn('void main()', section(guide, name))
                self.assertIn('fn main()', section(guide, 'hello'))
                self.assertIn('fn area(width: int, height: int) -&gt; int', section(guide, 'functions'))
                self.assertIn('fn add_bonus(ref int score, bonus: int)', section(guide, 'functions'))
                self.assertIn('for auto i in 0..5', section(guide, 'control'))
                self.assertIn('impl Player.combat', section(guide, 'struct-class'))
                self.assertIn('pub init(.name)', section(guide, 'struct-class'))
                self.assertIn('Shape::Circle', section(guide, 'enum'))
                project = section(guide, 'project')
                for term in ('import geometry::vec as geo;', 'geo::dot(v, v)',
                             'part "player/combat.kirx";', 'pub struct Vec2', 'target/debug/myapp'):
                    self.assertIn(term, project)
                self.assertNotIn('import geometry.vec;', project)
                self.assertIn('fn test_add()', section(guide, 'test'))
                self.assertIn('await answer', section(guide, 'parallel'))
                self.assertIn('VCPKG_ROOT', section(guide, 'install'))
                self.assertIn(f'kirx update --version {VERSION}', guide)

    def test_language_reference(self):
        for language in self.languages:
            with self.subTest(language=language):
                reference = self.page(language, 'reference')
                self.assertIn('fn add(a: int, b: int) -&gt; int', section(reference, 'functions'))
                self.assertIn('if (ready) run();', section(reference, 'control'))
                self.assertNotIn('波カッコの必須', reference)
                self.assertNotIn('Braces <code>{ }</code> are always required.', reference)
                self.assertIn('impl Box&lt;T&gt;', section(reference, 'struct'))
                self.assertIn('drop {', section(reference, 'class'))
                self.assertIn('impl Counter as Readable', section(reference, 'interface'))
                self.assertIn('Box&lt;int&gt;::count', section(reference, 'generics'))
                self.assertNotIn('inheritance, static members', section(reference, 'generics'))
                self.assertNotIn('ジェネリック型の継承・', section(reference, 'generics'))
                self.assertIn('async scope', section(reference, 'threads'))
                unsupported = section(reference, 'not-yet')
                self.assertNotIn('async', unsupported)
                self.assertNotIn('await', unsupported)
                self.assertIn('import geometry::vec as geo;', section(reference, 'modules'))
                self.assertIn('noalloc', section(reference, 'memory'))
                self.assertIn('kirx import-cpp', section(reference, 'cpp'))

    def test_library_tools_and_vulkan(self):
        for language in self.languages:
            with self.subTest(language=language):
                library = self.page(language, 'stdlib')
                for term in ('clear_keep_capacity()', 'reserve(64)', 'Slice&lt;T&gt;',
                             'Span&lt;T&gt;', 'with_span', 'with_slice'):
                    self.assertIn(term, section(library, 'list'))
                self.assertIn('std.simd', section(library, 'parallel'))
                self.assertIn('scope.async', section(library, 'thread'))
                self.assertIn('fn test_add()', section(library, 'test'))
                tools = self.page(language, 'tools')
                for term in ('kirx import-cpp demo.hpp', 'kirx export-cpp lib.kirx',
                             'KIRX_LTO=1', 'KIRX_PGO=generate', 'KIRX_PGO=use',
                             'KIRX_LLVM_CLANG', 'KIRX_NO_LLVM_CACHE=1',
                             f'kirx update --version {VERSION}', 'kirx.path'):
                    self.assertIn(term, tools)
                self.assertNotIn('v0.3.1', section(tools, 'update'))
                self.assertNotIn('void test_', section(tools, 'test'))
                vulkan = self.page(language, 'vulkan')
                for term in ('KIRX_HOT_RELOAD=1', 'sh shaders/build.sh', 'background.rgb',
                             'RenderDoc', 'issues/222', 'issues/239', 'VCPKG_ROOT'):
                    self.assertIn(term, vulkan)

    def test_navigation_and_rebuilding(self):
        for language in self.languages:
            for page in PAGES:
                with self.subTest(language=language, page=page):
                    filename = f'{page}.html'
                    original = (self.source / language / filename).read_text(encoding='utf-8')
                    current = self.page(language, page)
                    parsed = parse(current)
                    self.assertEqual(parse(original).sections, parsed.sections)
                    self.assertIn(VERSION, current)
                    self.assertIn(f'changelog.html#{VERSION}', current)
                    self.assertEqual((self.output / language / filename).read_bytes(),
                                     (self.second / language / filename).read_bytes())
                    blocks = re.findall(r'<!-- release-doc:([\w-]+) -->', current)
                    self.assertEqual(len(blocks), len(set(blocks)))
                    for link in set(parsed.links) - set(parse(original).links):
                        if link.startswith(('https://', 'http://')):
                            continue
                        target, _, anchor = link.partition('#')
                        path = self.output / language / (target or filename)
                        self.assertTrue(path.is_file(), link)
                        if anchor:
                            self.assertIn(anchor, parse(path.read_text(encoding='utf-8')).ids, link)


if __name__ == '__main__':
    unittest.main()
