# AIEngine — AI が開発・テストプレイする前提の国産 3D ゲームエンジン（Phase 0 簡易版）

**Windows ネイティブ（.exe） / C++20 / Direct3D 12 / テキストだけのデータ / GUI エディタなし**

- 3 人チーム + 各自の AI（DeepSeek Flash など）でゲームを開発・公開することを想定
- 人間は「実際のゲーム画面（.exe のウィンドウ）」を見るだけ。調整・実装・テストプレイは AI が担当
- シーン・設定・ログ・レポートは **すべて JSON テキスト**。バイナリのエディタデータは使わない
- 同じシミュレーションコードを「手動プレイ」「可視オートプレイ」「ヘッドレス自動テスト」で共有

> これは Phase 0 の動く最小版。ゲーム内容は「Collector Playground」— シアンの自機を動かして金色の結晶 9 個を全部集める 3D プロトタイプ。

---

## 今できること（Phase 0 完了分）

| 機能 | 内容 |
|---|---|
| ネイティブ 3D 描画 | Win32 ウィンドウ + Direct3D 12（D3D12 直接、追加ライブラリなし）。透視カメラ、深度バッファ、メッシュ描画、グリッド床、フォグ、リムライト、スペキュラ |
| メッシュ | `sphere` / `cube` / `plane` / `diamond` を手続き生成（Phase 1 で glTF 読み込みに拡張予定） |
| シーン | `scenes/collector.json`（テキスト JSON）。カメラ、プレイヤー、ライティング、エンティティ、コンポーネントを定義 |
| シミュレーション | 60Hz 固定ステップ・決定論的。プレイヤー移動（加減速・境界クランプ）、ジャンプ、偽物理の球バウンサー |
| エンティティ/コンポーネント | `transform`, `color/emissive`, `grid`, `body`（動く球）, `collectible`, `motion`（回転・上下） |
| ゲームルール（デモ） | 9 個の結晶を集めるとクリア。`R` でリセット |
| 手動プレイ | `AIEngine.exe` 起動 → ウィンドウ表示。WASD/矢印: 移動、Space: ジャンプ、R: リセット、Esc: 終了 |
| 可視オートプレイ | `AIEngine.exe watch` — AI ボットが実際にプレイする様子をウィンドウで表示 |
| ヘッドレス自動テスト | `AIEngine.exe sim` — ウィンドウも GPU も使わず高速に自動プレイし、合否とレポートを出力 |
| 自動テストプレイのボット | `greedy`（最寄り結晶へ向かう）/ `idle`（何もしない・異常系確認用）/ `wander`（決定論的ランダム移動） |
| スクリーンショット | `watch --shots <dir>` で PNG を自動保存（Windows Imaging Component 使用）。AI が画像を読んで見た目を確認できる |
| 状態ログ | `--log <file>` で JSONL の時系列状態ログ（プレイヤー位置・速度・入力・最寄り結晶・収集数） |
| プレイテストレポート | `--report <file>` で合否チェック付き JSON（収集数、境界、接地、NaN、スタック、軌跡ハッシュ） |
| 決定論性の検証 | 同一シーン・同一ボットなら `stateHash` が一致。`tools\playtest.bat` で自動検証 |

### まだ無いもの（Phase 1 以降）
- 物理エンジン（Jolt 予定）・当たり判定の一般化（今は球と床のみ）
- glTF/GLB モデル読み込み、テクスチャ、スキンメッシュアニメーション
- 影・PBR ライティング・ポストプロセス・アンチエイリアス
- テキスト/HUD/UI・フォント・サウンド・BGM
- ゲームパッド、キーコンフィグ、セーブ、設定画面、ローカライズ
- MCP サーバー（AI から直接エンジンを操作）、ホットリロード
- Steamworks 連携、配布用パッケージング、インストーラ

---

## 必要な環境

- Windows 10/11（Direct3D 12 対応 GPU。WARP でも動作可）
- Visual Studio 18 Community（MSVC v14.52、CMake、Ninja 同梱）— この PC は確認済み
- 追加の外部ライブラリ・パッケージマネージャは不要（Windows SDK のみ）

## ビルド

```bat
cd AIEngine
tools\build.bat
```

成功すると `build\bin\AIEngine.exe` ができる。`shaders/` と `scenes/` は自動で exe の隣にコピーされる。

シェーダ（`shaders/basic.hlsl`）は **起動時に D3DCompile でコンパイル** されるので、シェーダだけの変更なら再ビルド不要（`build\bin\shaders` へコピーすれば反映）。

## 遊ぶ・見る

```bat
:: 1) 手動プレイ（ウィンドウが開く）
build\bin\AIEngine.exe

:: 2) AI が自動プレイする様子をウィンドウで見る（約 11 秒で終了）
build\bin\AIEngine.exe watch --bot greedy

:: 3) スクショとレポートを出しながら可視オートプレイ
build\bin\AIEngine.exe watch --bot greedy --shots shots\demo --shot-every 90 --report reports\watch_report.json --log reports\watch_log.jsonl

:: 4) ヘッドレス自動テスト（ウィンドウなし・決定論的）
build\bin\AIEngine.exe sim --bot greedy --report reports\sim_greedy.json --log reports\sim_greedy.jsonl
```

### 全コマンド

| コマンド | 説明 |
|---|---|
| `AIEngine.exe [play] [--scene <file>]` | 手動プレイ。WASD/矢印: 移動、Space: ジャンプ、R: リセット、Esc: 終了 |
| `AIEngine.exe watch [options]` | 可視オートプレイ。`--bot`, `--frames`, `--shots <dir>`, `--shot-every <n>`, `--report`, `--log`, `--log-every` |
| `AIEngine.exe sim [options]` | ヘッドレス自動テスト。`--shots` 以外は watch と同じ。合格で終了コード 0、不合格で 1 |
| `AIEngine.exe --help` | 使い方 |

- `--bot <greedy|idle|wander>`（既定: `greedy`）
- `--frames <n>`（既定: 3600 = 60 秒）。クリア後 45 フレーム経過でも終了
- `--shots <dir>`（watch のみ）。`frame_00001.png` 形式の定期保存、クリア時、最終フレームは `final.png`
- `--shot-every <n>`（既定: 60、0 で定期保存オフ）
- `--scene <file>`（既定: exe 隣の `scenes/collector.json`。相対パスは exe のフォルダ → カレントの順に解決）

### 自動テスト

```bat
tools\playtest.bat
```

1. `sim --bot greedy` が 9/9 収集して PASS（終了コード 0）
2. 2 回実行して `stateHash` が一致（決定論性）
3. `sim --bot idle --frames 300` が FAIL（終了コード 1）— テストが「常に合格」になっていないことの確認

---

## レポートとログの形式

`--report` の JSON（例: `reports/sim_greedy.json`）:

```json
{
  "scene": "...", "sceneName": "Collector Playground", "mode": "sim", "bot": "greedy", "seed": 1,
  "result": "passed", "passed": true,
  "frames": 628, "simSeconds": 10.466, "cleared": true, "clearedFrame": 583, "clearedTime": 9.716,
  "collectibles": { "collected": 9, "total": 9 },
  "events": [ { "orb": "orb_01", "frame": 85, "time": 1.416 } ],
  "distanceTraveled": 65.9,
  "metrics": {
    "maxAbsX": 10.5, "maxAbsZ": 10.158, "minPlayerY": 0.5, "maxPlayerY": 0.5,
    "longestSlowStreakSeconds": 0.0, "finalPlayerPos": [ ... ], "stateHash": "f3dd4c07d56f5920"
  },
  "thresholds": { "stuckAfterSeconds": 2.5, "boundsEpsilon": 0.02, "groundEpsilon": 0.02 },
  "checks": [
    { "name": "all_collectibles_collected", "passed": true, "detail": "9/9 collected, cleared=true" },
    { "name": "player_in_bounds", "passed": true, "detail": "..." },
    { "name": "player_above_ground", "passed": true, "detail": "..." },
    { "name": "no_nan_or_inf", "passed": true, "detail": "..." },
    { "name": "not_stuck", "passed": true, "detail": "..." }
  ]
}
```

`--log` の JSONL（1 行 1 JSON）の主なキー:
`frame`, `time`, `player [x,y,z]`, `vel [vx,vy,vz]`, `collected`, `total`, `cleared`, `nearestOrb`, `nearestDist`, `speed`, `input [x,z]`

---

## ディレクトリ構成

```
AIEngine/
├─ CMakeLists.txt
├─ README.md / AGENTS.md / llms.txt     ← 人間用・AI 用ドキュメント
├─ shaders/basic.hlsl                    ← HLSL（起動時コンパイル）
├─ scenes/collector.json                 ← デモシーン（テキスト JSON）
├─ tools/build.bat                       ← ビルド
├─ tools/playtest.bat                    ← 自動テスト
├─ src/
│  ├─ main.cpp                           ← CLI・play/watch/sim の各ループ・レポート出力
│  ├─ game.h/.cpp                        ← 決定論的シミュレーション（Game::step）。描画に非依存
│  ├─ bot.h/.cpp                         ← ボット（Bot）と計測・チェック（Playtest）
│  ├─ scene.h/.cpp                       ← scene JSON の読み込み・検証
│  ├─ json.h/.cpp                        ← 最小 JSON パーサ/シリアライザ
│  ├─ renderer.h/.cpp                    ← Direct3D 12 レンダラ（オフスクリーン描画→読み戻し対応）
│  ├─ platform_win32.h/.cpp              ← Win32 ウィンドウ・キーボード入力
│  ├─ png.h/.cpp                         ← WIC による PNG 保存
│  └─ vecmath.h                          ← ベクトル演算
├─ build/bin/AIEngine.exe                ← ビルド成果物（git 対象外）
├─ reports/                              ← レポート/ログ（git 対象外）
└─ shots/                                ← スクリーンショット（git 対象外）
```

## 設計のキモ（AI ファースト）

1. **テキストが正** — シーン・レポート・ログは JSON。差分レビューも AI の読み書きも簡単
2. **同じコードで人間もボットもプレイ** — ボットは `InputState`（移動ベクトル + ジャンプ）を返すだけ。人間の入力と完全に同じ経路を通る
3. **ヘッドレスの決定論的テスト** — `Game::step(InputState, 1/60)` は GPU もウィンドウも触らない。60 秒のテストが一瞬で終わり、`stateHash` で再現性を機械検証できる
4. **AI が自分の目で見る仕組み** — `watch --shots` がレンダリング結果を PNG に読み戻す。AI は画像を開いて「暗い」「カメラが変」「物が埋まっている」を直せる
5. **ネイティブ D3D12 を薄く** — オフスクリーン RT に描いてバックバッファへコピー。スクショは同じオフスクリーン RT の読み戻しで、表示とテストの絵が一致する
6. **GUI エディタなし** — 編集は JSON と C++ のみ。ウィンドウはプレイ画面とオートプレイ表示のためだけに存在する

## 3 人チーム + AI での進め方

- 各自の AI にはまず **`AGENTS.md`** と **`llms.txt`** を読ませる（このリポジトリの前提・規約・API を書いてある）
- 変更前後で必ず `tools\build.bat` と `tools\playtest.bat` を実行。`watch --shots` で画像も確認
- 担当を分けやすい領域: ゲームロジック/シーン設計（`game.cpp`, `scenes/`）、描画・シェーダ（`renderer.cpp`, `shaders/`）、テスト・ボット・ツール（`bot.cpp`, `main.cpp`, `tools/`）
- 外部ライブラリ追加・シーン仕様・CLI の変更は `llms.txt` と README を更新して共有する

## ロードマップ

| Phase | 内容 |
|---|---|
| **0（完了）** | ネイティブ D3D12 描画、テキストシーン、決定論的 60Hz、可視/ヘッドレス実行、ボット自動テスト、スクショ読み戻し、JSON レポート |
| 1 | Jolt Physics 導入、glTF/GLB モデル読み込み、テクスチャ、シャドウマップ、PBR 風ライティング、スキンメッシュアニメーション、HUD テキスト、サウンド、カメラ強化、MCP サーバー、ホットリロード |
| 2 | ゲーム向け基盤: 状態機械/イベント、セーブ、設定・キーコンフィグ、UI キット、steam 向けパッケージング、Steamworks 差し込み、クラッシュログ、CI |
