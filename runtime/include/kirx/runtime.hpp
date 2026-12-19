// kirx のランタイムライブラリ (kirx-rt) をまとめて読み込むヘッダ。
// 生成された C++ コードはこのヘッダだけをインクルードすればよい
// (docs/tech-stack.md §3)。
//
// 個々の機能 (Rc, COW の String / List, panic など) は kirx/ の下に
// 別のヘッダとして追加し、ここからインクルードする。
//
// ランタイムは例外を使わない（-fno-exceptions でコンパイルできる）。
#pragma once

#include "kirx/array.hpp"   // IWYU pragma: export
#include "kirx/box.hpp"     // IWYU pragma: export
#include "kirx/convert.hpp" // IWYU pragma: export
#include "kirx/cpp.hpp"     // IWYU pragma: export
#include "kirx/defer.hpp"   // IWYU pragma: export
#include "kirx/format.hpp"  // IWYU pragma: export
#include "kirx/generic.hpp" // IWYU pragma: export
#include "kirx/int.hpp"     // IWYU pragma: export
#include "kirx/io.hpp"      // IWYU pragma: export
#include "kirx/json_value.hpp" // IWYU pragma: export
#include "kirx/list.hpp"    // IWYU pragma: export
#include "kirx/map.hpp"     // IWYU pragma: export
#include "kirx/panic.hpp"   // IWYU pragma: export
#include "kirx/pointer.hpp" // IWYU pragma: export
#include "kirx/rc.hpp"      // IWYU pragma: export
#include "kirx/result.hpp"  // IWYU pragma: export
#include "kirx/stdlib.hpp"  // IWYU pragma: export
#include "kirx/string.hpp"  // IWYU pragma: export
#include "kirx/thread.hpp"  // IWYU pragma: export
#include "kirx/unique.hpp"  // IWYU pragma: export
#include "kirx/view.hpp" // IWYU pragma: export

#include <expected>   // IWYU pragma: export
#include <functional> // IWYU pragma: export
#include <optional>   // IWYU pragma: export
#include <tuple>      // IWYU pragma: export
#include <variant>    // IWYU pragma: export
