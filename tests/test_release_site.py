"""日英の正式リリースページと Linux 向け導入案内を検証する。"""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
REPO = 'https://github.com/K-SoftwareDeveloper/kirx'
VERSION = 'v0.9.0'
ASSETS = (
    'kirx-0.9.0-linux-x86_64.tar.gz',
    'kirx-0.9.0-source.tar.gz',
    'kirx.vsix',
    'SHA256SUMS',
)


def build_site(source, output):
    subprocess.run(
        [sys.executable, str(ROOT / 'tools/build_release_site.py'),
         '--source', str(source), '--output', str(output)],
        check=True,
    )


class ReleaseSiteTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.output = Path(cls.temp.name) / 'published'
        cls.source = ROOT / 'site'
        cls.originals = {
            p.relative_to(cls.source): p.read_bytes()
            for p in cls.source.rglob('*.html')
        }
        build_site(cls.source, cls.output)
        cls.languages = (
            (cls.output, 'Latest', 'Preview', 'migration-0.9.0.en.md',
             'officially supports Linux only'),
            (cls.output / 'ja', '最新', '開発中', 'migration-0.9.0.md',
             '正式サポートは Linux のみ'),
        )

    def test_release_pages(self):
        for directory, latest, preview, guide, platform in self.languages:
            with self.subTest(language=directory.name):
                home = (directory / 'index.html').read_text(encoding='utf-8')
                log = (directory / 'changelog.html').read_text(encoding='utf-8')
                self.assertEqual(home.count('href="changelog.html#v0.9.0"'), 1)
                self.assertEqual(home.count('<strong>v0.9.0</strong>'), 1)
                self.assertNotIn('href="changelog.html#v0.8.0"', home)
                self.assertNotIn('href="changelog.html#v0.7.0"', home)
                self.assertNotIn(f'<strong>v0.9.0</strong> {preview}', home)
                self.assertIn(platform, home)
                self.assertIn(f'{REPO}/releases/tag/{VERSION}', home)
                self.assertIn(f'{REPO}/blob/{VERSION}/docs/guide/{guide}', home)
                self.assertTrue((ROOT / 'docs' / 'guide' / guide).is_file())
                self.assertIn(f'v0.9.0<span>{latest}</span>', log)
                self.assertNotIn(f'v0.9.0<span>{preview}</span>', log)
                versions = ('v0.9.0', 'v0.8.0', 'v0.7.0')
                for version in versions:
                    self.assertEqual(log.count(f'<section id="{version}">'), 1)
                    self.assertEqual(log.count(f'<a href="#{version}">'), 1)
                for a, b in zip(versions, versions[1:]):
                    self.assertLess(log.index(f'<section id="{a}">'),
                                    log.index(f'<section id="{b}">'))
                    self.assertLess(log.index(f'<a href="#{a}">'),
                                    log.index(f'<a href="#{b}">'))
                    self.assertNotIn(f'{b}<span>{latest}</span>', log)
                section = log.split('<section id="v0.9.0">', 1)[1].split('</section>', 1)[0]
                self.assertIn('datetime="2027-01-01"', section)
                self.assertIn(platform, section)
                self.assertIn(f'{REPO}/blob/{VERSION}/docs/guide/{guide}', section)
                self.assertIn(f'{REPO}/releases/tag/{VERSION}', section)
                self.assertIn(f'{REPO}/tree/{VERSION}', section)
                for feature in ('fn', 'Player.combat', 'init(.name)', 'drop', '::',
                                'part', 'Result', 'GCC 16', 'RenderDoc'):
                    self.assertIn(feature, section)
                for number in (222, 239):
                    self.assertIn(f'/issues/{number}', section)
                for asset in ASSETS:
                    self.assertEqual(section.count(
                        f'href="{REPO}/releases/download/{VERSION}/{asset}"'), 1)
                previous = log.split('<section id="v0.8.0">', 1)[1].split('</section>', 1)[0]
                self.assertIn('datetime="2026-12-30"', previous)
                self.assertIn('/releases/tag/v0.8.0', previous)
                self.assertIn('/issues/218', previous)
                self.assertIn('/issues/239', previous)
                self.assertIn('LTO', previous)
                self.assertIn('PGO', previous)

    def test_linux_installation(self):
        for directory, _, _, guide, platform in self.languages:
            with self.subTest(language=directory.name):
                home = (directory / 'index.html').read_text(encoding='utf-8')
                getting_started = (directory / 'guide.html').read_text(encoding='utf-8')
                self.assertIn(platform, getting_started)
                self.assertIn(f'/blob/{VERSION}/docs/guide/{guide}', getting_started)
                self.assertIn('install.sh', getting_started)
                self.assertIn('Clang 19', getting_started)
                self.assertIn('GCC 14', getting_started)
                self.assertIn('<tr><td>Linux</td>', getting_started)
                for text in (home, getting_started):
                    for obsolete in ('MSYS2', 'Homebrew', 'Apple Clang', 'brew install',
                                     '<tr><td>macOS</td>', '<tr><td>Windows</td>',
                                     'hello.exe', 'installing on Linux, macOS, and Windows'):
                        self.assertNotIn(obsolete, text)
                tools = (directory / 'tools.html').read_text(encoding='utf-8')
                stdlib = (directory / 'stdlib.html').read_text(encoding='utf-8')
                vulkan = (directory / 'vulkan.html').read_text(encoding='utf-8')
                self.assertNotIn('hello.exe', tools)
                self.assertNotIn('brew install glfw', stdlib)
                self.assertNotIn('Windows C runtime', stdlib)
                self.assertNotIn('Windows C ランタイム', stdlib)
                self.assertNotIn('Windows exit codes', stdlib)
                self.assertNotIn('Windows の終了コード', stdlib)
                self.assertNotIn('MoltenVK', vulkan)
                self.assertIn('gfx.glfw', stdlib)
                if directory == self.output:
                    self.assertIn('Windows and input', stdlib)
                    self.assertIn('Open Vulkan windows without a context', stdlib)

    def test_home_examples(self):
        for directory, *_ in self.languages:
            with self.subTest(language=directory.name):
                home = (directory / 'index.html').read_text(encoding='utf-8')
                self.assertIn('fn main()', home)
                self.assertNotIn('void main()', home)
                self.assertIn('fn score(text: string) -&gt; int', home)
                self.assertIn('fn greet(sky: Sky) -&gt; string', home)
                self.assertIn('Sky::Night', home)
                self.assertIn('for auto name in names', home)
                self.assertIn('for auto n in squares', home)
                self.assertIn('par_map((x: int)', home)

    def test_originals_and_assets(self):
        for relative, original in self.originals.items():
            with self.subTest(path=relative):
                self.assertEqual((self.source / relative).read_bytes(), original)
                self.assertTrue((self.output / relative).is_file())
        for asset in ('site.js', 'style.css', 'favicon.svg'):
            self.assertEqual((self.output / asset).read_bytes(),
                             (self.source / asset).read_bytes())

    def test_rebuilding_generated_site_is_idempotent(self):
        second = Path(self.temp.name) / 'second'
        build_site(self.output, second)
        for path in self.output.rglob('*.html'):
            relative = path.relative_to(self.output)
            with self.subTest(path=relative):
                self.assertEqual(path.read_bytes(), (second / relative).read_bytes())

    def test_output_inside_source_is_rejected(self):
        with tempfile.TemporaryDirectory() as temp:
            source = Path(temp) / 'site'
            source.mkdir()
            result = subprocess.run(
                [sys.executable, str(ROOT / 'tools/build_release_site.py'),
                 '--source', str(source), '--output', str(source / '_site')],
                capture_output=True, text=True,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('outside the source site', result.stderr)
            self.assertFalse((source / '_site').exists())


if __name__ == '__main__':
    unittest.main()
