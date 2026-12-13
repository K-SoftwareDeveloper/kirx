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
template<class T> class Box {
    T value;
public:
    Box(T v) : value(v) {}
    T get() const { return value; }
    void set(T v) { value = v; }
};
void unsupported(int *p);
}
""")
    api = root / "api.kirx"
    command = [sys.executable, tool, header, "--type", "i32", "--type", "f64", "-o", api]
    generated = subprocess.run(command, capture_output=True, text=True, check=True)
    assert "Skipping unsupported" in generated.stderr
    original = api.read_bytes()
    assert subprocess.run(command, capture_output=True).returncode != 0
    assert api.read_bytes() == original
    main = root / "main.kirx"
    main.write_text("""
import api;
void main() {
    auto box = api.Box_i32(20);
    box.set(api.add(box.get(), 1));
    println(api.twice(box.get()));
    println(api.twice(1.25));
}
""")
    assert subprocess.check_output([sys.argv[1], "run", main], text=True) == "42\n2.5\n"
