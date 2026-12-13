"""Run with python3 tests/cli/import_cpp.py path/to/kirx."""
import subprocess
import sys
import tempfile
from pathlib import Path


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    header = root / "demo.hpp"
    header.write_text("""
namespace demo {
inline int add(int x, int y) { return x + y; }
template<class T> T answer() { return T(42); }
template<class T> T twice(T x) { return x + x; }
template<class T> class Box {
    T value;
public:
    Box(T v) : value(v) {}
    T get() const { return value; }
    void set(T v) { value = v; }
};
template<class T, class U> U scale(T factor, const U& value) { return value * factor; }
template<class T, class U> struct Pair {
    T a;
    U b;
    Pair(T x, U y) : a(x), b(y) {}
    U product() const { return a * b; }
};
inline void increment(int& x) { ++x; }
void unsupported(int *p);
}
""")
    api = root / "api.kirx"
    command = [sys.argv[1], "import-cpp", "--python", sys.executable, header, "--type", "i32", "--type", "f64", "--type", "i32,f64", "-o", api]
    generated = subprocess.run(command, capture_output=True, text=True, check=True)
    assert "Skipping unsupported" in generated.stderr
    original = api.read_bytes()
    assert subprocess.run(command, capture_output=True).returncode != 0
    assert api.read_bytes() == original
    main = root / "main.kirx"
    main.write_text("""
import api;
void main() {
    println(api.answer_i32());
    auto box = api.Box_i32(20);
    box.set(api.add(box.get(), 1));
    println(api.twice(box.get()));
    println(api.twice(1.25));
    int factor = 2;
    api.increment(ref factor);
    println(api.scale(factor, 0.5));
    auto pair = api.Pair_i32_f64(factor, 2.5);
    println(pair.product());
}
""")
    assert subprocess.check_output([sys.argv[1], "run", main], text=True) == "42\n42\n2.5\n1.5\n7.5\n"
