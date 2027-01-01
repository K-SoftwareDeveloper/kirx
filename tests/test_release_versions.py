"""本体、エディタ、npm のロックファイルの版番号を照合する。"""

import json
import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def read_json(path):
    return json.loads((ROOT / path).read_text(encoding="utf-8"))


def compiler_version():
    source = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    matches = re.findall(
        r"^\s*project\(\s*kirx\s+VERSION\s+(\d+\.\d+\.\d+)(?=\s|\))",
        source,
        flags=re.MULTILINE,
    )
    if len(matches) != 1:
        raise ValueError("CMakeLists.txt の kirx の版番号を一意に取得できません")
    return matches[0]


class ReleaseVersions(unittest.TestCase):
    def test_vcpkg_matches_compiler(self):
        self.assertEqual(read_json("vcpkg.json")["version-semver"], compiler_version())

    def test_editor_packages_match_compiler(self):
        expected = compiler_version()
        for directory in ("editors/vscode", "editors/tree-sitter-kirx"):
            with self.subTest(directory=directory):
                package = read_json(f"{directory}/package.json")
                self.assertEqual(package["version"], expected)

    def test_lock_files_match_packages(self):
        for directory in ("editors/vscode", "editors/tree-sitter-kirx"):
            with self.subTest(directory=directory):
                package = read_json(f"{directory}/package.json")
                lock = read_json(f"{directory}/package-lock.json")
                self.assertEqual(lock["name"], package["name"])
                self.assertEqual(lock["version"], package["version"])
                self.assertEqual(lock["packages"][""]["name"], package["name"])
                self.assertEqual(lock["packages"][""]["version"], package["version"])

    def test_tree_sitter_metadata_matches_compiler(self):
        metadata = read_json("editors/tree-sitter-kirx/tree-sitter.json")["metadata"]
        self.assertEqual(metadata["version"], compiler_version())


if __name__ == "__main__":
    unittest.main()
