# MatsuyamaAI_GameProject

松山AIゲーム事業の講義で、チーム3人で制作するゲームのリポジトリです。

## チーム

| 名前 | GitHub | 担当 |
| --- | --- | --- |
| 森岡 大地 | [@MoriokaDaichi](https://github.com/MoriokaDaichi) | TODO |
| Reo Tachibana | [@Reo-spec](https://github.com/Reo-spec) | TODO |
| TODO | TODO | TODO |

## ゲーム概要

TODO: タイトル・ジャンル・コンセプトを書く

## 使用エンジン

チームで開発している独自エンジン **AIEngine**（C++20 / Direct3D 12 / Windows ネイティブ、AI が開発・テストプレイしやすい構成）を使う。現在は Phase 0（ランタイム）＋ Sprint 0（ネイティブ GUI エディタ **AIEngine Studio** 搭載）まで完了。

- 配置場所: [`AIEngine/`](AIEngine/)
- 詳しい説明: [`AIEngine/README.md`](AIEngine/README.md)
- AI に作業させるときは、まず [`AGENTS.md`](AGENTS.md)、[`AIEngine/AGENTS.md`](AIEngine/AGENTS.md)、[`AIEngine/llms.txt`](AIEngine/llms.txt)、[`CODING_RULE.md`](CODING_RULE.md) を読ませる

### ビルドとテスト

必要なもの: Windows 10/11、Visual Studio（C++ ワークロード。CMake・Ninja 同梱。エディション・バージョンは問わず `tools\build.bat` が自動検出）

```bat
cd AIEngine
tools\build.bat        :: ビルド → build\bin\AIEngine.exe と AIEngineStudio.exe
tools\playtest.bat     :: 自動テスト（ボットのクリア・決定論性・異常系）
tools\studio.bat       :: GUI エディタ AIEngine Studio を起動
build\bin\AIEngine.exe :: 手動プレイ（WASD 移動 / Space ジャンプ / R リセット / Esc 終了）
```

## ディレクトリ構成

```
AIEngine/              エンジン本体（CMake プロジェクト）
├─ src/                C++ ソース
├─ shaders/            HLSL シェーダ（起動時にコンパイル）
├─ scenes/             シーン定義（JSON）
├─ tools/              ビルド・テスト・Studio 起動用バッチ
├─ third_party/imgui/  Dear ImGui（MIT・vendoring）
├─ docs/studio.png     Studio のスクリーンショット
├─ README.md           エンジンの説明
├─ AGENTS.md           AI 向けの作業規約
└─ llms.txt            AI 向けの API / CLI リファレンス
AGENTS.md              このリポジトリで AI に作業させるときの入口
CODING_RULE.md         コーディング規約（命名・const・チームと AI の進め方）
.editorconfig          文字コード（UTF-8・BOMなし）と改行（CRLF）を統一
```

ゲーム固有のコード・アセットの置き場所（`Game/` を分けるか、`AIEngine/` 内に置くか）は、ゲーム内容が決まったら決める。

## 開発の進め方

- `main` は常にビルドできる状態を保つ
- コードを書くときは [`CODING_RULE.md`](CODING_RULE.md) に従う
- 作業は `feature/<内容>` ブランチを切って、Pull Request でマージする
- コミットメッセージは「何を・なぜ変えたか」が分かるように書く
- ビルド成果物や大きな元アセット（FBX・動画など）はコミットしない（`.gitignore` 参照）
