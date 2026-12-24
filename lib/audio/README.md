# audio.sound

miniaudio を使う C++23 向けの音声パッケージです。`sound.create()` は既定デバイスを開きます。第3引数で再生デバイスを選べます。既定は -1、列挙順の番号は 0 から始まります。出力先がない場合や初期化失敗時は `Err` を返します。デバイスを使わずに検証する場合は `sound.create(true)` を指定します。

```kirx
import audio.sound;

void main() {
    auto engine = sound.create(true).unwrap();
    int bgm = sound.play(ref engine, "music.wav", true, 0.4).unwrap();
    int effect = sound.play(ref engine, "hit.wav", false, 0.8, true).unwrap();
    println(engine.position(effect, 2.0, 0.0, -3.0));
    auto samples = sound.mix(ref engine, 4800).unwrap();
    println(samples.len);
    println(engine.stop(bgm));
    engine.close();
}
```

再生ごとに別のIDを払い出します。音量は非負の線形ゲインです。`listener` はリスナーの位置、`position` は音源の位置を設定します。同時再生は最大256音です。オフライン出力は左右交互の f32、既定のサンプルレートは48000Hzです。

エンジンをコピーすると内部状態を共有します。最後の参照が解放されると、音源に続いてエンジンを破棄します。制御APIは同じスレッドから呼び出してください。miniaudio は MIT No Attribution またはパブリックドメインで提供されています。
