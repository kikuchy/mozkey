# Mozkey 音声コンテキスト補正の試作

対象の Mozkey リビジョンは `ba398762010647a2f564801d574d3fdffa395470`。試作は方式 B の候補リランキングを、模擬の音声認識結果と候補で検証する。

## 処理の流れ

1. 認識側で結果ごとに発話時刻、結果 ID、改訂番号、確定状態、抽出語を渡す。試作の入力は抽出済みの語で、自然言語処理は呼び出し側の責務とする。
2. セッションの `AudioContextBuffer` が結果をメモリに保持する。同じ結果の改訂は置き換え、確定後の改訂と遅れて届いた旧版を棄却する。保持期間は既定 60 秒、設定範囲は 30〜120 秒。結果は最大 128 件、結果ごとに先頭 16 語までを調べ、各語は 96 UTF-8 バイトまで受け付ける。
3. 音声処理側で `Snapshot` を作る。変換側では公開済みのスナップショットを読み、その時点の発話からの経過時間で重みを減衰させる。未確定の観測は確定の 4 分の 1 とする。
4. `FindAudioContextPromotion` が、読みと語の表記が一致する既存候補を上位 5 件から探す。元の候補順位、先頭候補の根拠、コスト差を考慮し、昇格する候補のインデックスを返す。既定は無効で、プライベート入力や保護された順位も判定に使う。閾値とコスト差の上限は試作用で、実データで調整する。

試作の入出力はメモリ内の値で完結する。候補一覧の更新、候補確定、学習の扱いは、Mozkey への統合時に既存経路で扱う。認識結果が途切れた場合にも、定期的に新しいスナップショットを作って期限切れのデータを破棄する。停止やリセットではバッファと公開済みのスナップショットを両方破棄する。

## Mozkey の統合先

- macOS では `src/mac/main.mm` が `IMKServer` を起動する。`src/mac/mozc_imk_input_controller.mm` がキーイベントと `commands::Context` を `SendKeyWithContext` でサーバーに送り、Secure Event Input では入力欄を `PASSWORD` として扱う。音声コンテキストも送信側と変換側の両方でプライベート入力と設定を確認する。
- 通常変換では `EngineConverter::Convert` が変換後に左文脈によるリランキングを行い、固定候補を優先してから候補一覧を組み立てる。方式 B の統合候補はこの候補一覧の組み立て前で、固定候補、ユーザー辞書、保護属性と、候補の選択・確定の整合性を検証する。音声で昇格した候補の学習を抑えるには、通常変換と予測の確定経路で `NO_LEARNING` の適用範囲を確認する。ライブ変換と予測変換はそれぞれの経路で同様に確認する。
- 方式 A の `topic` と `profile` は `src/session/session.cc` が設定から読み、`ZenzPromptBuilder` が個別の条件として組み立てる。既存の実装ではそれぞれ最大 64 文字に制限される。動的な語彙情報は独立した条件として評価し、既存の入力済み文脈は IME の入力欄から取得する。
- 方式 C では動的な読み・表記ペアが必要になる。`Converter::ResolveExternalConversionSegments` などの既存の読み検証経路を調べ、読みが一意に確認できる語だけをセッション内の候補として評価する。

## ビルドと検証

Mozkey のビルド環境を構成済みの場合、`src` で試作用のテストを実行できる。

```sh
bazelisk test //engine:audio_context_reranker_test --test_output=errors
```

試作の C++ ファイルは Mozkey のビルドツールに依存せず、C++20 コンパイラと GoogleTest 1.17.0 でもコンパイルできる。以下はリポジトリのルートで `GTEST_DIR` に GoogleTest ソースの `googletest` サブディレクトリを指定して実行する。

```sh
c++ -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -pthread \
  -Isrc -I"$GTEST_DIR/include" -I"$GTEST_DIR" \
  src/engine/audio_context_reranker.cc \
  src/engine/audio_context_reranker_test.cc \
  "$GTEST_DIR/src/gtest-all.cc" "$GTEST_DIR/src/gtest_main.cc" \
  -o /tmp/mozkey-audio-context-test
/tmp/mozkey-audio-context-test
```

Linux では Bazel 9.0.2 と、AddressSanitizer・UndefinedBehaviorSanitizer を有効にした GCC 14.2 で、それぞれ 7 テストが通過した。仕様の同音異義語 7 例について、コンテキストなしと無関係な語では順位を維持し、関連語では期待した候補を昇格させた。候補と語はいずれもテストデータで、Mozc 辞書の候補網羅率や実際の変換正解率は未計測。既存の macOS インストーラー判定の隔離テストも 27 件通過した。

## macOS での作業

macOS 向けパッケージは既存の `.github/workflows/macos.yaml` を基に、Xcode がある Apple Silicon の macOS でビルドする。音声機能の最初の検証環境は `SpeechAnalyzer` を利用できる macOS 26 を想定する。Swift ヘルパーで AVFoundation のマイク取得から始め、日本語ロケールの可否、モデル導入後のオフライン認識、認識結果までの遅延を `SpeechTranscriber` と `DictationTranscriber` で比較する。続いて Core Audio tap の権限、再生の継続、複数プロセスに分かれる音声を確認する。[Apple の SpeechAnalyzer 解説](https://developer.apple.com/videos/play/wwdc2025/277/) [Core Audio taps](https://developer.apple.com/documentation/coreaudio/capturing-system-audio-with-core-audio-taps)

ヘルパーとのローカル IPC、キャッシュの受け渡し、Secure Event Input、通常・ライブ・予測変換、Notion やブラウザでの入力、レイテンシ、CPU・メモリ、長時間安定性は未検証。既存のインストール先と識別子を共有する Mozkey パッケージを試す場合は、独立した検証用 Mac 環境を用意する。今回の試作を実行した後は、生成したテストバイナリを削除すればよい。実際の入力ソース登録と復旧手順は macOS 実機で確認する。[Mozkey のインストーラーテスト資料](https://github.com/koyasi777/mozkey/blob/ba398762010647a2f564801d574d3fdffa395470/src/mac/MOZKEY_MACOS_INSTALL_TESTING.md)

## 変更箇所

- `src/engine/audio_context_reranker.h` と `src/engine/audio_context_reranker.cc` にセッション内の語の管理と候補昇格の判定を追加。
- `src/engine/audio_context_reranker_test.cc` に模擬データでのテストを追加。
- `src/engine/BUILD.bazel` に試作ライブラリとテストのターゲットを追加。
