# shader.compiler

GLSL には shaderc の `glslc`、HLSL には Microsoft の `dxc` を使います。コンパイラは PATH に置くか、最後の引数で実行ファイルを指定します。事前コンパイル済みのファイルを読むだけなら、どちらのツールも不要です。

```kirx
import shader.compiler;

void main() {
    auto vertex = compiler.spirv("mesh.vert", "mesh.vert.spv",
        compiler.Stage.Vertex, ["include"]).unwrap();
    auto pixel = compiler.dxil("mesh.hlsl", "mesh.ps.dxil",
        compiler.Stage.Fragment, "ps", ["include"]).unwrap();
    println(vertex.len);
    println(pixel.len);
}
```

出力先には入力と異なる専用のファイルを指定してください。パスはプロジェクトの実行ディレクトリを基準に解決します。コンパイル失敗時は標準エラーと標準出力の診断を返します。シェルを介さず引数を個別に渡します。

`load_spirv` は先頭マジックとサイズ、`load_dxil` はコンテナの識別子、サイズ、各パートの範囲、DXIL パートの有無を検査します。シェーダの意味検証はドライバまたは専用の検証ツールに委ねます。

`examples/shader_build` はインクルードを含むシェーダの事前コンパイル例です。両ツールのある環境で実行すると、正常な出力の再読み込みと、GLSL・HLSL 両方のエラーのファイル名と行番号を確認します。
