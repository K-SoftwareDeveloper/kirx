# kirx コマンドでプロジェクトを作り、ビルドして実行する（docs/spec.md §11）。
#
#   cmake -DKIRX=<kirx の実行ファイル> -DWORK=<作業ディレクトリ> -P project.cmake
#
# kirx new → kirx run（終了コード、サブディレクトリから）→ kirx build --release
# （オーバーフローはラップアラウンド）→ 変更なしでもう一度ビルド、を確かめる。

cmake_minimum_required(VERSION 3.25)

if(NOT KIRX OR NOT WORK)
    message(FATAL_ERROR "KIRX と WORK を指定する")
endif()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
set(app "${WORK}/app")

# 実行して、終了コードと出力を変数に入れる
function(kirx_run out_code out_stdout out_stderr dir)
    execute_process(
        COMMAND "${KIRX}" ${ARGN}
        WORKING_DIRECTORY "${dir}"
        RESULT_VARIABLE code
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
    )
    set(${out_code} "${code}" PARENT_SCOPE)
    set(${out_stdout} "${stdout}" PARENT_SCOPE)
    set(${out_stderr} "${stderr}" PARENT_SCOPE)
endfunction()

function(expect_eq what actual expected)
    if(NOT "${actual}" STREQUAL "${expected}")
        message(FATAL_ERROR "${what}: `${expected}` のはずが `${actual}`")
    endif()
endfunction()

# --- kirx new ---------------------------------------------------------------
kirx_run(code out err "${WORK}" new app)
expect_eq("kirx new の終了コード" "${code}" "0")
foreach(file kirx.toml src/main.kirx .gitignore)
    if(NOT EXISTS "${app}/${file}")
        message(FATAL_ERROR "kirx new が ${file} を作っていない")
    endif()
endforeach()

# 作ったばかりのプロジェクトはそのまま実行できる
kirx_run(code out err "${app}" run)
expect_eq("Hello, world! の終了コード（${err}）" "${code}" "0")
expect_eq("Hello, world! の出力" "${out}" "Hello, world!\n")
# 実行ファイルの拡張子（Windows では .exe）
set(exe "")
if(CMAKE_HOST_WIN32)
    set(exe ".exe")
endif()
if(NOT EXISTS "${app}/target/debug/app${exe}")
    message(FATAL_ERROR "target/debug/app${exe} がない")
endif()

# 空でないディレクトリには作らない
kirx_run(code out err "${WORK}" new app)
expect_eq("空でないディレクトリへの kirx new" "${code}" "1")

# --- モジュールに分ける・終了コード・サブディレクトリから ---------------------------
set(ENV{KIRX_PCH} 1)
file(MAKE_DIRECTORY "${app}/src/math")
file(WRITE "${app}/src/math/ops.kirx" "public int add(int a, int b) => a + b;\n")
file(WRITE "${app}/src/main.kirx" [=[
import math.ops;

int main() {
    int big = 2147483647;
    big = ops.add(big, 1);
    println(big);
    return 3;
}
]=])
# デバッグビルドでは、オーバーフローで panic する
kirx_run(code out err "${app}/src/math" run)
if(code EQUAL 0 OR code EQUAL 3)
    message(FATAL_ERROR "デバッグビルドでオーバーフローが panic しなかった（${code}）")
endif()

# --release ではラップアラウンドする。main の戻り値が終了コード
kirx_run(code out err "${app}/src/math" run --release)
expect_eq("kirx run --release の終了コード（${err}）" "${code}" "3")
expect_eq("kirx run --release の出力" "${out}" "-2147483648\n")

kirx_run(code out err "${app}" build --release)
expect_eq("kirx build --release の終了コード（${err}）" "${code}" "0")
execute_process(COMMAND "${app}/target/release/app${exe}" RESULT_VARIABLE code OUTPUT_VARIABLE out)
expect_eq("target/release/app の終了コード" "${code}" "3")

# --- 変更がなければ C++ に変換し直さない ----------------------------------------
file(TIMESTAMP "${app}/target/gen/main.cpp" before "%s")
file(TIMESTAMP "${app}/target/kirx-state.txt" state_before "%s")
execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 1.1)
kirx_run(code out err "${app}" build)
expect_eq("2 回目の kirx build の終了コード（${err}）" "${code}" "0")
file(TIMESTAMP "${app}/target/gen/main.cpp" after "%s")
file(TIMESTAMP "${app}/target/kirx-state.txt" state_after "%s")
expect_eq("変更なしのビルドでの gen/main.cpp の更新時刻" "${after}" "${before}")
expect_eq("変更なしのビルドでの kirx-state.txt の更新時刻" "${state_after}" "${state_before}")

# CMake のビルド時設定も引き続き有効。
set(previous_parallel "$ENV{CMAKE_BUILD_PARALLEL_LEVEL}")
set(ENV{CMAKE_BUILD_PARALLEL_LEVEL} invalid)
kirx_run(code out err "${app}" build)
expect_eq("不正な並列数のビルド終了コード" "${code}" "1")
if(NOT err MATCHES "CMAKE_BUILD_PARALLEL_LEVEL")
    message(FATAL_ERROR "CMake の並列数のエラーが報告されていない: ${err}")
endif()
set(ENV{CMAKE_BUILD_PARALLEL_LEVEL} "${previous_parallel}")
if(previous_parallel STREQUAL "")
    unset(ENV{CMAKE_BUILD_PARALLEL_LEVEL})
endif()

# CMake キャッシュを失った場合は、記録した構成から復元する。
file(REMOVE "${app}/target/release/cmake/CMakeCache.txt")
kirx_run(code out err "${app}" build --release)
expect_eq("キャッシュを削除した後のビルド終了コード（${err}）" "${code}" "0")

# 同じ宣言を保った実装変更と、公開シグネチャの変更をそれぞれ増分ビルドする。
file(WRITE "${app}/src/math/ops.kirx" "public int add(int a, int b) => a - b;\n")
kirx_run(code out err "${app}" run --release)
expect_eq("実装変更後の終了コード（${err}）" "${code}" "3")
expect_eq("実装変更後の出力" "${out}" "2147483646\n")

file(WRITE "${app}/src/math/ops.kirx" "public i64 add(i64 a, i64 b) => a + b;\n")
file(WRITE "${app}/src/main.kirx" [=[
import math.ops;
void main() {
    println(ops.add(2147483647i64, 1i64));
}
]=])
kirx_run(code out err "${app}" run --release)
expect_eq("シグネチャ変更後の終了コード（${err}）" "${code}" "0")
expect_eq("シグネチャ変更後の出力" "${out}" "2147483648\n")
unset(ENV{KIRX_PCH})

# モジュールを消すと、生成した C++ も消える
file(REMOVE "${app}/src/math/ops.kirx")
file(WRITE "${app}/src/main.kirx" "void main() {\n    println(\"only main\");\n}\n")
kirx_run(code out err "${app}" run)
expect_eq("モジュールを消した後の出力（${err}）" "${out}" "only main\n")
if(EXISTS "${app}/target/gen/math/ops.cpp")
    message(FATAL_ERROR "消したモジュールの target/gen/math/ops.cpp が残っている")
endif()

# --- エラー ------------------------------------------------------------------
# プロジェクトの外では、ファイルを渡さないとビルドできない
kirx_run(code out err "${WORK}" build)
expect_eq("プロジェクトの外での kirx build" "${code}" "1")
if(NOT err MATCHES "E0011")
    message(FATAL_ERROR "E0011 が報告されていない: ${err}")
endif()

file(REMOVE_RECURSE "${WORK}")
