"""Run with python3 tests/cli/import_cpp.py path/to/kirx."""
import subprocess
import sys
import tempfile
from pathlib import Path

tool = Path(__file__).resolve().parents[2] / "tools/import_cpp.py"
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    header = root / "demo.hpp"
    header.write_text("""
namespace demo {
inline int add(int x, int y) { return x + y; }
template<class T> T twice(T x) { return x + x; }
void unsupported(int *p);
}
""")
    generated = subprocess.run(
        [sys.executable, tool, header, "--type", "i32", "--type", "f64"],
        capture_output=True, text=True, check=True)
    assert "Skipping unsupported" in generated.stderr
    (root / "api.kirx").write_text(generated.stdout)
    main = root / "main.kirx"
    main.write_text("""
import api;
void main() {
    println(api.twice(api.add(20, 1)));
    println(api.twice(1.25));
}
""")
    assert subprocess.check_output([sys.argv[1], "run", main], text=True) == "42\n2.5\n"
