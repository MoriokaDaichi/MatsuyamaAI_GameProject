# AIEngine 高性能化 指示書（Sprint 21〜）

この文書は、`AIEngine/` を「高画質・高FPSの3Dゲームを作れるエンジン」にするための、AI向けの作業指示書である。
2026-12-25 時点の `main`（`837fc7b`、Sprint 20 完了）のコードを確認して書いた。**行番号は書いていない。関数名・変数名で検索し、必ず今のコードを読んでから変更すること。** この文書と実際のコードが食い違っていたら、コードを正とし、食い違いを報告する。

置き場所: `AIEngine/docs/ENGINE_UPGRADE_PLAN.md`

---

## 1. 目標

| 項目 | 今 | 目標 |
|---|---|---|
| 描画FPS | ランタイムは60Hz固定（Studioは`Present(1,0)`の垂直同期） | 上限なし / 60 / 120 / 144 / 240 / 垂直同期を選べる |
| ゲーム計算 | 60Hz固定 | **60Hz固定のまま**（描画だけ速くし、間を補間する） |
| 解像度 | 1280×720固定（ランタイムのウィンドウとStudioビューポート） | 1080p・1440p・4K、フルスクリーン、内部解像度の倍率 |
| 物の数 | 1個ずつ描画命令、画面外も描く | 1,000個で120FPS、5,000個で60FPS（1080p） |
| 色の計算 | 8bit。物体を描く時点でトーンマップ済み | HDR（16bit浮動小数）で計算し、最後にトーンマップ |
| 影 | 1枚（2048²） | カスケードシャドウ（遠近で分割） |
| ライト | 最大8灯 | 128灯以上 |
| キャラクター | 静的モデルのみ | glTFのスケルタルアニメーション |

FPSの目標値は仮の値である。Sprint 21 で基準PCの実測が出たら、人間が確定する。

## 2. 絶対に守ること

1. 作業前に読む: ルートの `AGENTS.md` → `AIEngine/AGENTS.md` → `AIEngine/llms.txt` → `CODING_RULE.md` → この文書。
2. **ゲームの結果を変えない。** `tools\playtest.bat` は全Sprintで `ALL OK`、`stateHash = f3dd4c07d56f5920`、628フレームのまま。変わったら自分の変更が間違っている。期待値のほうを書き換えない。
3. `game.*` / `bot.*` / `scene.*` / `json.*` にWindows・D3D12・実時間を持ち込まない。`sim` はGPUなしで動くこと。
4. 外部ライブラリを追加しない。必要だと思ったら、作業を止めて人間に提案する。
5. 既存のシーンJSONとCLIを壊さない。新しいキーは省略可能にし、`scene.cpp` の読み込み・保存、`validate.cpp`、Studio、`llms.txt`、`README.md` を同じPRでそろえる。
6. **測ってから直し、直してから測る。** 「速くなったはず」は禁止。同じPC・同じ条件の前後の数値をPRに書く。
7. **やっていないことを「確認した」と書かない。** 実行できなかった項目は「未確認」と理由を書く。
8. 1 Sprint = 1 PR。**PRのbaseは必ず `main` にする**（前のブランチをbaseにしない）。次のブランチは**直前のSprintのブランチの先端から**切り、最初は 21a から 21b を切る。前のPRが未マージの間は差分に前のSprintも含まれるため、**PR本文の先頭に必ず次を書く**:
   - `先にマージするPR: #番号`
   - `このSprintだけの差分: https://github.com/MoriokaDaichi/MatsuyamaAI_GameProject/compare/前のブランチ...このブランチ`
   - `マージ方法: Create a merge commit（Squash / Rebaseは使わない）`
   PRの承認とマージは別のチームメンバーが行う。**マージを待たず次のSprintへ自動で進む（Sprint 31まで毎回の許可は不要）。**
9. 自分で承認・マージしない。`main` に直接pushしない。**rebase と force push は禁止**。
10. 頼まれていない機能追加、全体の書き直し、無関係な整形をしない。
11. 各Sprintの開始時に、`origin/main` と未マージの全PRのコメント・レビューを確認する。修正依頼があれば該当するブランチで直してから、後ろのブランチへ**順番に merge で取り込む**。`main` が進んでいたら、今のブランチへ **merge** で取り込み、ビルドとテストをやり直す。
12. テストの期待値変更、エラーの抑制、`waitIdle` の追加でごまかさない。原因を直す。

## 3. 毎Sprintの手順

1. 開始時に `origin/main` と未マージの全PRのコメント・レビューを確認する。次のブランチは直前のSprintのブランチの先端から `feature/engine-sprint<番号>-<内容>` を作る（最初は 21a → 21b）。`main` が進んでいたら今のブランチへ merge で取り込み、ビルドとテストをやり直す。
2. 対象コードを読み、**変更するファイル・方針・危ない点・確認方法**を先に短く報告する。「止まって聞く条件」（7章）に当てはまらなければ、そのまま進む。
3. 変更前の数値を取る（Sprint 21 で `bench` ができてから）。
4. 小さく実装し、区切りごとにビルドする。
5. 次をすべて実行する。

```bat
cd AIEngine
tools\build.bat
tools\playtest.bat
build\bin\AIEngine.exe validate --scene scenes\collector.json --strict
tools\portability_check.bat
build\bin\AIEngine.exe watch --bot greedy --frames 90 --shots shots\check
```

6. Sprint 21a 以降は、`--gpu-debug` を付けた play / watch / Studio でも実行し、**エラー0件**を確認する。Sprint 21b 以降は `bench` も取る。
7. `shots\check\` のPNGを**画像として開いて見る**。変更前のPNGと並べ、意図した違いだけかを確かめる。`image-diff` の数値も使う。画像を開けない環境なら「画像未確認」と報告する。
8. Studio（`tools\studio.bat`）も起動する。`SceneGpu` はStudioと共用なので、描画を変えたら必ず確認する。
9. ドキュメントを更新し、PRを出す前に自分の差分を最初から読み直して、レビュー担当のつもりで問題を探して直す。
10. PRを出す（base は `main`、本文先頭に「先にマージするPR」「このSprintだけの差分」「マージ方法: Create a merge commit（Squash / Rebaseは使わない）」）。合格条件ごとの「合格 / 不合格 / 未確認」と根拠、bench の前後、画像を載せる。
11. push 後、CI の成功を確認する。失敗したら直す。
12. 指示書8章の表を更新する。状態は「PR作成済み・レビュー待ち」とし、「完了」はマージ後だけ使う。次のSprintへ進む。

### 計測方法（Sprint 22 以降の bench 比較）
- 変更前の exe・shaders・scenes・assets を git 管理外の別フォルダに保存しておく。
- 変更前→変更後→変更前→変更後…と交互に、それぞれ5回測る。各回の p50 と p95 を全部載せ、中央値で比べる。
- 変更前の5回の p50 で、最大が最小の1.3倍を超えたら「測定が不安定」と書き、原因を調べて測り直す。
- 測定中はビルドや他の重い処理を動かさない。ウイルス対策ソフトなど PC の設定は変えない。
- 8章の表には、交互に測ったときの「変更前 → 変更後」を書く。

### PR本文に書くこと
- 先頭に「先にマージするPR: #番号」「このSprintだけの差分: <compare URL>」「マージ方法: Create a merge commit（Squash / Rebaseは使わない）」
- 何を・なぜ変えたか
- 実行したコマンドと結果（`stateHash` を含む）
- 合格条件ごとの「合格 / 不合格 / 未確認」と根拠
- `bench` の前後の表（GPU名・解像度・ビルド種別も書く）
- 変更前後のスクリーンショット
- 未確認の項目、残っている問題

## 4. 今のコードの弱点（確認済み）

| # | 場所 | 問題 |
|---|---|---|
| A | `main.cpp` の `paceFrame` と `runPlay` | 1描画=1計算で60FPSに固定。描画が遅れるとゲーム全体がスローになる |
| B | `renderer.cpp` の `Present(1, 0)`（Studio のメインループにもあり） | 垂直同期間隔が常に1。ただしウィンドウモードのフリップモデルでは常にブロックするとは限らず、ランタイムの60Hz固定は主に `paceFrame` が担っている |
| C | `renderer.cpp` / `studio.cpp` の `D3D12CreateDevice(nullptr, ...)` | GPUを選んでいない（`CreateDXGIFactory1` のみ）。デバッグレイヤーもない |
| D | `SceneGpu::ensureTexture` / `ensureModel` | **描画する物ごと・毎フレーム**、ファイルの存在と更新時刻をディスクに確認している（空パスのアイテムは早期 return） |
| E | `DrawItem` | テクスチャやモデルのパスを `std::string` で持ち、毎フレームコピーしている |
| F | `SceneGpu::record` | 視界の外の物も描く。同じメッシュも1個ずつ描く。粒子も1粒1命令 |
| G | 頂点・インデックスバッファ | CPU側のUPLOADヒープに置いたまま。※手続きメッシュは頂点バッファのみ（インデックスバッファなし）、glTFモデルはVB/IBともUPLOAD、HUDの頂点リングもUPLOAD |
| H | テクスチャ | ミップマップなし（`MipLevels = 1`）。遠くがちらつき、キャッシュ効率も悪い |
| I | `runUploadCommands` | 画像1枚ごとにGPUの完了を待つ |
| J | `kSrvHeapSize = 256` | 画像の上限が低い。再読み込みした古い画像の枠も返却されない（SceneGpuの値。Studioの`Dx12Host`にも別の64枠ヒープがある） |
| K | `PSMain` など | 物体を描く時点で `grade()` を通し、8bitに書き込む。半透明やブルームがトーンマップ後の色で計算される（`ParticlePSMain` は `grade()` を通さないが同じ8bitターゲットへ加算） |
| L | `VSMain` の法線変換 | `gModel` をそのまま掛けている。XYZで倍率が違う物は、法線と陰影が狂う（`ShadowVSMain` の法線方向オフセットも同様） |
| M | `SceneGpu::init(…, 1280, 720, …)` | 解像度が固定。※リテラル `1280, 720` を渡しているのは Studio。ランタイムは固定スタイルの 1280×720 ウィンドウの幅・高さを `Renderer::init` 経由で渡している |
| N | CI | GPU描画を一度も実行しない。シェーダのコンパイルエラーすら検出できない |

### 指示書と実コードのずれ（Sprint 21a 実装時に追記）

- **B**: `Present(1, 0)` は `renderer.cpp` だけでなく `studio.cpp` のメインループにもある。`paceFrame` のコメントどおり、ウィンドウモードのフリップモデルでは `Present(1, 0)` が常にブロックするとは限らない。
- **G**: 手続きメッシュ（sphere/cube/plane/diamond）は頂点バッファのみでインデックスバッファを持たない。glTFモデルのVB/IBがUPLOADヒープ。HUDの頂点リングもUPLOAD。
- **J**: `kSrvHeapSize = 256` は `SceneGpu` の値。Studio の `Dx12Host` にも ImGui 用の独自 `kSrvHeapSize = 64` がある。
- **FPS**: 「60で固定」はランタイム（`play` / `watch`）の話。Studio は実時間アキュムレータ + `Present(1, 0)` の垂直同期で動く。
- **M**: `SceneGpu::init(..., 1280, 720, ...)` のリテラルは Studio のみ。ランタイムは `Window::create(..., 1280, 720, ...)` の固定ウィンドウサイズを `Renderer::init` に渡す。
- **CI（Sprint 21b）**: 元の「`watch --warp` で数フレーム」は、`watch` の終了コードがプレイテスト合否（短時間実行は不合格で exit 1）なので、`bench --warp --warmup 0 --frames 10` に変更する（後述）。
- **benchのフレーム待ち**: 「フレーム待ちなし」は `paceFrame` のスリープなし + 垂直同期OFFを意味する。2バッファのフェンス待ちは正しさのため残す。
- **デバッグレイヤー**: `ID3D12InfoQueue` は毎フレーム読み出して空にする（溜めすぎると捨てられるため）。起動時・終了時にも読み出す。デバッグレイヤーが使えない場合は Graphics Tools の案内を出して停止する。

---

## 5. Sprint 計画

### 第1部: 土台（この順番を変えない）

#### Sprint 21a — GPUデバイス共通化・高性能GPU選択・GPUエラー検出
目的: 以後の全作業を数値で判定できるようにするための土台。**このSprintでは高速化しない。**
※ 21a と 21b は2PRに分ける。21b は 21a が未マージでも、21a のブランチの先端から切って進める（PRのbaseは `main`）。

- GPUデバイス生成をランタイムと Studio で共通化する（`src/gpu_device.*`）。`IDXGIFactory6::EnumAdapterByGpuPreference` で高性能GPUを優先し、使えなければ従来の方法へフォールバック。選んだGPU名をログとレポートに出す。
- `--gpu-debug` を追加（play / watch / Studio）。デバイスを作る前に D3D12 デバッグレイヤーを有効にし、`ID3D12InfoQueue` の ERROR/CORRUPTION を標準エラー（Studioはコンソールログ）へ出す。**毎フレーム読み出して空にする**（起動時・終了時も読む）。1件でもあれば終了コード1。使えないPCでは「Graphics Toolsが必要」と表示して止める（黙って続けない）。
- 「GPUエラーによる終了」と「プレイテスト不合格による終了」はメッセージで区別する。
- `--warp`（ソフトウェアGPU）を追加（play / watch / Studio）。
- 既存エラーを見つけたら全種類を一覧にし、修正は機能追加と別コミットにする。直すと見た目が変わるもの・大きな設計変更が必要なものは直さずに報告して止まる。エラーの抑制・フィルタで0件にしない。
- ドキュメント（README / llms.txt / AGENTS.md）を同じPRで更新する。

合格条件: `--gpu-debug` で play / watch / Studio のエラー0件。既存エラーの一覧と修正内容をPRに記載。

#### Sprint 21b — GPUタイムスタンプ・bench・負荷シーン・F3・CI WARP描画
（21a のブランチの先端から切って着手する。PRのbaseは `main`。）

- GPUタイムスタンプ（`D3D12_QUERY_TYPE_TIMESTAMP`）で、影・不透明・半透明・粒子・ポスト・HUDの時間を測る。結果はフェンスで完了を確認した過去フレームから読み、**測定のためにGPUを待たない**。
- 新コマンド `bench`: 垂直同期OFF（対応していれば `ALLOW_TEARING` を使う。`CheckFeatureSupport` で確認）。`play` / `watch` の Present は変えない。2バッファのフェンス待ちは残す。
  `AIEngine.exe bench --scene <file> --frames 600 --report reports\bench.json [--warmup <n>] [--width <w>] [--height <h>]`
- bench の時間は `frameMs`（全体）、`cpuWorkMs`（計算と命令記録）、`gpuWaitMs`（フェンス待ち）、`presentMs`、`gpuMs`（パス別と合計）に分けて記録する。
- `--warmup <n>`（既定120）を追加し、最初の n フレームは測定から捨てる。
- `--width` / `--height` で描画解像度を指定できるようにし、1280×720 と 1920×1080 の両方で測る。ウィンドウの大きさは変えなくてよい。
- クリアしても止まらず、指定フレーム数まで測る。終了コードは、正常に測れたら0、GPUエラーや例外なら1。クリアの成否は終了コードに影響させない。
- 負荷用シーンを作るスクリプト `tools\make_bench_scenes.ps1` と、`scenes\bench_1k.json`（1,000個）、`scenes\bench_5k.json`（5,000個）。メッシュ・色・大きさを混ぜ、約半分がカメラの外に出る配置。乱数はシード固定。`bench_1k` / `bench_5k` はカメラが動かないよう idle ボットで測る。`collector` は greedy で測る。
- レポートに入れる値: 上記の時間の平均・p50・p95・p99・最大、パス別GPU時間、描画命令数、三角形数、GPU名、解像度、Release/Debug、デバッグ有無、WARP有無。
- F3の表示（Studioはデバッグ表示）にCPU/GPU時間と描画命令数を足す。
- CI: `bench --warp --warmup 0 --frames 10` を実行してシェーダとパイプラインの作成まで通す。exit 1 を許容するラッパーは作らない。ランナーで動かない場合は、ログを添えて報告する（無理に通さない）。※CI の WARP 描画ステップは PR #27（feature/ci-warp-bench）で対応。
- D3D12の名前は使う前にWindows SDKのヘッダーで実在を確認する（例: タイムスタンプは `D3D12_QUERY_TYPE_TIMESTAMP`。`D3D12_QUERY_DATA_PAYMENT_COUNTER` は使わない）。

合格条件: `bench` の数値が取れること。同じ条件で3回実行し、p50のばらつきを報告する。

**性能目標（すべて 1080p、frameMs の p95）:**
- Sprint 24 の完了時: `bench_5k` が 6.9ms 以下
- Sprint 35 の完了時: 画質「高」の全機能ONで、`bench_1k` が 6.9ms 以下
- 画質を上げるSprintでは、増えたGPU時間をパス別に書く

#### Sprint 22 — 高FPS化（計算と描画の分離）
- 対象は `play`。`watch` は「1計算=1描画」のまま残す（スクショとテストの再現性のため）。
- 実時間をためて、1/60秒たまるごとに `game.step` を呼ぶ。1描画あたり最大4回、超えた分は捨てる。
- 描画は直前と現在の状態を補間する。`Entity` に直前の位置・向きを持たせ、`buildDrawList(out, alpha)`（既定 `alpha = 1`）で計算する。カメラ・プレイヤー・粒子も補間する。
- リセット・ロード・`spawn` などの瞬間移動では、直前=現在にして、画面を横切る残像を防ぐ。向きは近い回りで補間する。
- 直前の値は `stateHash` とセーブに**含めない**。
- **入力の取りこぼし防止:** 計算が0回のフレームで押されたジャンプは覚えておき、次の計算で1回だけ渡す。
- `audio.update` は実時間で進める。GIFの間引きは描画フレーム数ではなく時間で決める。
- `settings.json` に `vsync` と `fpsLimit`（0=無制限）を追加し、Studioの設定タブからも変更できるようにする。
- 垂直同期OFFは、ティアリング対応を `CheckFeatureSupport` で確認してから `ALLOW_TEARING` を使う。
- FPS上限の待ちは高精度タイマー（`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`、不可なら従来のスリープ）を使う。

合格条件: 30・60・144・無制限のどれでも、同じ時間に進む距離が同じ。144Hzで滑らかに見える（人間が確認）。ジャンプの取りこぼしがない。

#### Sprint 23 — 毎フレームの無駄をなくす
- D: ファイルの更新確認は0.5秒に1回まとめて行う。ライブリロードは残す。
- E: パスを整数の番号（ハンドル）に変え、`DrawItem` から文字列をなくす。`game.*` をGPUに依存させない。番号の割り当てはシーン読み込み時に行う。
- G: 頂点・インデックスをDEFAULTヒープへ移す。
- I: シーン読み込み時に必要な画像・モデルを先に全部読み、転送をまとめて1回だけ待つ。
- J: SRVの枠を2048に増やし、古い画像の枠をGPUの使用完了後に再利用する。
- 使用中の可能性があるGPUリソースは、フェンス完了まで解放しない。

合格条件: プレイ中、描画のためのファイル確認が毎フレーム発生しない。`bench_1k` のCPU時間が減っている。画像はSprint 22と一致する。

#### Sprint 24 — カリングとインスタンシング
- 視錐台カリング: メッシュごとの境界球で判定する。球・ひし形は半径1、立方体・平面は一辺1の形状であることに注意。glTFは読み込み時に境界を計算する。XYZで倍率が違う場合は最大の倍率を使う。
- 影は**ライト側の範囲**で別に判定する。画面外の物の影が消えてはいけない。
- 同じメッシュ・同じ素材の不透明物をまとめ、`DrawInstanced` / `DrawIndexedInstanced` で描く。粒子も同様。
- 半透明は奥から手前の順番を崩さない。
- 物ごとの値を置くバッファは、同時処理中のフレーム数だけ分ける。
- **落とし穴:** HLSLの `SV_InstanceID` には `StartInstanceLocation` が加算されない。開始位置をルート定数で渡すか、インスタンス用の頂点ストリームを使う。

合格条件: 画像がSprint 23と一致する。カメラを回しても物や影が急に消えない。`bench_1k` / `bench_5k` の描画命令数とCPU時間が大きく減っている。

> Sprint 21〜24 の数値を1つの表にまとめてPRに載せ、仮の目標のまま Sprint 25 へ進む（人間の確定は待たない）。

### 第2部: 画質

#### Sprint 25 — テクスチャと法線
- 全ミップを作る。ベースカラーは**リニアに変換してから**縮小する。法線マップは縮小後に正規化する。ORMはそのまま平均する。
- 異方性フィルタ（既定8倍、設定で変更可）。
- L: 法線は逆転置行列で変換する。XYZで倍率が違う球を使って、直ったことを画像で示す。

#### Sprint 26 — HDR描画
- シーンの色を `R16G16B16A16_FLOAT` にする。物体・空・粒子のシェーダから `grade()` を外し、リニアのまま書く。
- 最後の順番は **HDR → ブルーム → 露出・トーンマップ・ガンマ・彩度・コントラスト → FXAA → HUD**。FXAAはトーンマップ後の色に掛けるので、パスを分ける。
- ブルームは段階的な縮小・拡大で作る。発光を1より明るくできるよう、省略可能な `emissiveIntensity` を足す。
- MSAAの対応をHDR形式で確認し直す。明るい輪郭のギザギザが目立つ場合は、明るさで重み付けして解決する。
- 見た目は必ず変わる。デモのパラメーターを調整し、前後の画像を並べて人間に確認してもらう。

#### Sprint 27 — 解像度と画質設定
- ウィンドウのリサイズ、枠なしフルスクリーン、720p〜4K。
- 3Dだけの内部解像度の倍率（50〜100%）。HUDは常に画面の解像度で描く。
- 画質プリセット（低・中・高・最高）を `settings.json` に保存する。
- リサイズ時はGPUの完了を待ってから、解像度に依存するものだけ作り直す。最小化（0×0）で落ちないこと。
- マウスの当たり判定が解像度を変えてもずれないこと。

#### Sprint 28 — 影
- カスケードシャドウ3〜4枚。影の範囲をテクセル単位にそろえ、カメラ移動時の揺れを防ぐ。境目はなめらかに混ぜる。
- 比較サンプラを使った、やわらかい影。
- **落とし穴:** フレーム定数は1スロット256 float中196を使用済み。4枚分の行列を足すと入りきらない。広げるときは**64 floatの倍数**にする（ルートCBVのアドレスは256バイト境界が必須）。既存の `static_assert` を消さない。HLSLの `cbuffer` と同じ順番に保つ。

#### Sprint 29 — 環境光と遮蔽
- 深度プリパスとSSAO（またはGTAO）。遮蔽は**環境光だけ**に掛け、直接光には掛けない。
- MSAAの深度はそのままでは読めない。1サンプルの深度を作ってから使う。
- HDR環境マップによるIBL（拡散・鏡面・BRDFのLUT）。設定がないシーンでは今の計算を使う。
- 環境マップの素材を入れる前に、ライセンスを人間に確認する。

#### Sprint 35 — 多数のライト
- ライトを `StructuredBuffer` に移し、画面を区切って近くのライトだけ計算する（クラスタード / Forward+）。上限128灯以上。
- `kMaxSceneLights`、`validate`、Studioの上限表示もそろえる。
- 128灯の負荷用シーンを作って測る。

### 第3部: ゲーム制作に必要な機能

#### Sprint 36 — スケルタルアニメーション（残り）
※ Sprint 32/33（main にマージ済み）で CPU スキニング・1 クリップ再生・フローによる切替・クロスフェードまで実装済み。ここでは残り（GPU スキニング・ブレンドツリー・IK・モーフなど）を扱う。
- glTFのスキンとアニメーションを、既存の `cgltf` で読む。頂点シェーダで変形する。
- 再生・ループ・速度・2つの動きの切り替え（クロスフェード）。
- 再生時刻は `Game::step` で進め、決定論を守る。影にも変形を反映する。
- カリングの境界は、動きで手足がはみ出しても消えない大きさにする。
- 実装済み（Sprint 36 ブランチ）: GPU コンピュートスキニング（キャラクターごとに 1 フレーム 1 回だけ `SkinCS` で変形し、全影カスケード・深度プリパス・メイン描画で同じ結果を共有）、カメラとカスケード別のキャラクターカリング（全クリップ・フェード・固定パーツを含む保守的境界球）、頂点/骨上限と明確なメッセージ、`--cpu-skin` 比較経路、`bench_anim_1/10/50/100.json`。点検修正: 影・深度プリパスでも `srvHeap_` と param12（`t18`）をバインドするようにし、未定義テーブル読み（フレーム 1 の GPU スキン影欠け）を解消。計測と合格条件の結果は 8 章 ※36 と末尾のまとめを参照。

#### Sprint 37 以降 — 測った結果で決める
次は候補であり、**ボトルネックが数値で示されるまで着手しない**。

| 候補 | 着手する条件 |
|---|---|
| 描画命令の複数スレッド記録 | カリング・インスタンシング後もCPUの記録時間が主な原因 |
| LOD | 三角形の処理がGPU時間の主な原因 |
| 非同期読み込み | シーン読み込みやプレイ中の停止が問題になった |
| BC圧縮テクスチャ | VRAMが足りない |
| TAA | FXAA/MSAAでちらつきが残る |
| 超解像（FSRなど） | 4Kで目標に届かない。外部ライブラリなので事前承認が必要 |

---

## 6. よくある失敗

- **デバッグレイヤーの警告を無視する。** 画面が正しく見えても、別のPCで壊れる。
- **C++とHLSLの定数の並びがずれる。** 片方だけ直さない。
- **ルートシグネチャが64 DWORDを超える。** 増やす前に合計を計算してコメントに書く。
- **GPUが使用中のバッファを書き換える・解放する。** フェンスで完了を確認する。
- **`waitIdle` を足してエラーを消す。** FPSが落ちる。原因を直す。
- **Debugビルドや `--gpu-debug` 付きの数値で比較する。** 性能はReleaseかつデバッグなしで測る。
- **ランタイムだけ確認し、Studioを壊す。**
- **`stateHash` が変わったので期待値を直す。** 禁止。
- **ドキュメントに「確認済み」を写す。** 前のSprintの検証文を使い回さず、今回の実行結果だけを書く。

## 7. 止まらずに自分で決めてよいこと／必ず止まること

### 止まらずに自分で決めてよいこと
- 見た目の好み: 今の見た目に近い控えめな案を選び、他の案と画像をPRに書く
- 性能目標: 仮の目標のまま進める。Sprint 24 では実測の表をPRに載せて続ける
- 外部ライブラリや外部素材が欲しい: 使わずに自作で進める。環境マップはプログラムで生成する
- 目標のFPSに届かない: 数値と原因をPRに書いて次へ進む。ただし変更前より遅くなった最適化は取り消す
- 小さな機能が3回直しても動かない: その部分だけ取り消し、PRに「未実装」と書いて進める

### 必ず止まること（試したこと・エラー全文・必要な判断を書く）
- ビルド、playtest、CI のどれかが3回直しても通らない
- `stateHash` が `f3dd4c07d56f5920` から変わり、原因を直せない
- `--gpu-debug` のエラーを0件にできない
- 既存のJSON・CLI・セーブデータとの互換性を壊すしかない
- そのSprintの中心機能が作れず、後のSprintが成り立たない
- PCの設定変更や、管理者権限が必要になった

## 8. 進捗の記録

各Sprintの完了時に更新する。

基準PC: CPU 13th Gen Intel Core i7-13700F（16コア/24スレッド、2.10GHz） / GPU NVIDIA GeForce RTX 4060 Ti 8GB / メモリ 32GB / 画面 1920×1080 144Hz

| Sprint | PR | collector p95 (CPU/GPU ms) | bench_1k p95 | bench_5k p95 | 描画命令数 (1k) | 状態 |
|---|---|---|---|---|---|---|
| 21a 測定基盤 | #25 | | | | | マージ済み |
| 21b 計測/bench | #26 | frame 3.912 / gpu 0.813 | 7.913 | 50.286 | 4252 | マージ済み |
| 22 高FPS | #28 | collector 1080p 交互5回中央値: 変更前 0.588 → 変更後 0.535ms (p50) / 1.034 → 1.217ms (p95) | | | | マージ済み |
| 23 無駄取り | #29 | collector 1.181→1.324（不安定） | 43.057→4.599 | 203.426→6.695（不安定） | 4252 | マージ済み |
| 24 カリング | #30 | 1.060→1.049（p50 0.506→0.505） | 1.138→1.081 | 4.280→1.962（5回とも6.9ms未満・達成） | 92 | マージ済み |
| 25 テクスチャ | #31 | frame 1.136→1.106 / gpu 0.425→0.427 | 1.243→1.232 | 1.486→1.477 | 92 | マージ済み |
| 26 HDR | #33 | frame 1.196→1.197 / gpu 0.427→0.429 | 1.197→1.191 | 1.488→1.554 | 104 | マージ済み |
| 27 解像度 | #34 | 保留（Sprint 36 実行ファイルで再測定試行: GPU 使用中のプロセス名: PathOfExileSteam.exe / blender.exe、2026-12-27 05:30〜06:00 に5分おき最大 30 分待つも空かず。クリーン取得は 1080p 50% の5回中央値のみ: frame p50/p95 0.7217/1.1962ms、gpu total p50/p95 0.5775/0.6175ms） | 1080p 100% 未測定（保留・性能合否未確認）。1080p 50% gpu p95 0.6175（5回中央値・クリーン） | 4K 100% 未測定（保留・性能合否未確認）。1080p 75% は2回のみ（参考 frame p50 1.0165/1.0119ms、gpu total p50 0.8561/0.8540ms、3回目以降 Blender 起動で無効） | 224 | マージ済み |
| 28 影 | #35 | frame 1.1801→1.1595 / gpu 0.4291→0.4936 | 1.1653→1.2820 | 1.5497→2.4404 | 188（104→188） | マージ済み |
| 29 環境光 | #36 | frame 1.1482→1.1814 / gpu p95 0.4936→0.6810（p50 0.4669→0.6420、+depth 0.0133・+ao 0.1659） | 1.2696→1.3741 | 2.4148→2.9731 | 222（188→222） | マージ済み |
| 30 フロー効果音 | #38 | | | | | マージ済み |
| 31 Studio 移動ギズモ | #39 | | | | | マージ済み |
| 32 スキニング | #41 | | | | | マージ済み |
| 33 アニメーション切替 | #42 | | | | | マージ済み |
| 34 品質修正 | #45 | 保留（Sprint 36 実行ファイルで再測定試行: GPU 使用中のプロセス名: PathOfExileSteam.exe / blender.exe、最大 30 分待つも空かず・未測定） | 保留（未測定・性能合否未確認） | 保留（未測定・性能合否未確認） | 224（+2、AO ぼかし） | PR作成済み・レビュー待ち |
| 35 多数のライト | #46 | 保留（Sprint 36 実行ファイルで再測定試行: GPU 使用中のプロセス名: PathOfExileSteam.exe / blender.exe、最大 30 分待つも空かず・未測定） | 保留（未測定・性能合否未確認） | 保留（未測定・性能合否未確認） | 224（同数） | PR作成済み・レビュー待ち |
| 36 スケルタルアニメーション（残り） | #47 | bench_anim_100 frame p50/p95 4.199→0.972 / 5.967→1.511（点検修正後再測定 4.073→1.013 / 6.230→1.561、GPU total p50 3.911→0.912、cpuWork p50 2.295→0.485）。最終 exe（7fc52c1）での再測定は PathOfExileSteam.exe 使用中のため保留・未確認 | bench_anim_100 p95 1.511（点検修正後再測定 1.561、5 回すべて ≤2.105、目標 6.9ms 以下を達成）。最終 exe 再測定は保留・未確認 | —（collector/bench_1k/5k は同等・画像 0 px）。最終 exe 再測定は保留・未確認 | 83（4,835→83） | PR 作成済み・レビュー待ち |

※ 36 の最終再測定（2026-12-27 05:30〜06:00、Sprint 36 実行ファイル 7fc52c1、1920×1080・Release・high・デバッグなし・600 frames・warmup 120・5 回中央値の予定）: 開始直前の nvidia-smi は GPU 使用率 2〜6%・ゲーム等の他プロセスなしで、1080p 50% の 5 回と 1080p 75% の 2 回を取得した。しかし 05:30:09 の after スナップショットで `blender.exe` が使用を開始し、05:45 / 05:50 / 05:55 / 06:00 の 5 分おき確認（最大 30 分）でも `PathOfExileSteam.exe` / `blender.exe` が GPU を使用中（使用率 55〜100%・VRAM 4.6〜7.1 GiB）で空かず、終了させていない。したがって解像度 9 条件の残り 7 条件と、`bench_lights` / `bench_anim_100` / `collector` / `bench_1k` / `bench_5k` の最終 exe での 5 回中央値は **「保留（GPU 使用中のプロセス名: PathOfExileSteam.exe / blender.exe）」・性能の合否は未確認**。クリーンに取得できた一部: 1080p 50% の 5 回中央値 frameMs p50/p95 0.7217/1.1962ms、gpuMs total p50/p95 0.5775/0.6175ms、draws 224、resolutionResources 14、gpuErrors 0、exit 0。1080p 75% は 2 回のみ（frame p50 1.0165/1.0119ms・p95 1.4339/1.4341ms、gpu total p50 0.8561/0.8540ms・p95 0.9547/0.9637ms）で 3 回目以降は Blender 起動のため無効。前の Sprint 34 / 35 の保留もこの再測定では解消できなかった。

※ 23 は Sprint 22 先端（f0936a9）の exe と変更後の exe を、同じ作業フォルダに置いた同一の `scenes/`・`shaders/`・`assets/`・`locales/` を使って cwd 統一で、1920×1080・Release・600 frames（warmup 120）・交互5回（奇数回は変更前→変更後、偶数回は変更後→変更前）で再測定した p95 の中央値。p50 中央値は collector 0.612→0.542、bench_1k 31.636→0.982、bench_5k 156.804→4.184ms。変更前 p50 の最大/最小は collector 1.18、bench_1k 1.01、bench_5k 1.39（>1.3 のため不安定）。変更後の bench_5k は frameMs p50 の最大/最小 1.25 だが、内訳は gpuWaitMs p50 2.32、gpuMs total p50 1.71、opaque p50 1.87、presentMs p50 1.31 と >1.3 で不安定。測定中の GPU クロック（nvidia-smi）は SM 2.64〜2.76GHz・VRAM 9001MHz でほぼ一定だったが、他プロセス（PathOfExileSteam.exe が GPU 66〜90%・VRAM 5.6GB を常時使用）が動作していた。**安定していないため、bench_5k の frameMs p95 6.695ms を Sprint 24 目標 6.9ms 以下「達成」とは書かない。** 各回の cpuWorkMs / gpuWaitMs / presentMs / gpuMs（合計とパス別）の p50・p95 と、Sprint 23 修正（シェーダー再読み込みのトランザクション化、Studio の preloadScene 失敗を1回だけ表示）の検証は PR #29 を参照。

※ 24 は Sprint 23 先端（04383c0）の exe と本ブランチの exe を共通作業フォルダ・同一 `scenes/`・`assets/`・`locales/` で、1920×1080・Release・デバッグなし・600 frames（warmup 120）・交互5回測定したフレーム時間（collector は greedy、bench_1k/5k は idle。奇数回は変更前→変更後、偶数回は変更後→変更前）。測る直前と直後に nvidia-smi で他プロセスを確認し、ゲーム等の GPU 使用プロセスは無し（常駐デスクトップの Chrome 最大 7.37%、dwm/System/Overwolf 各 4.11% 以下、GPU 使用率 0〜20%・GPU クロック 210〜705MHz・VRAM 約 1.9GB）。前回の測定は他プロセス（PathOfExileSteam.exe が GPU 92%・VRAM 5968MiB）が動作しており無効のため測り直した。変更前→変更後の frameMs p50 中央値 / p95 中央値: collector 0.506→0.505 / 1.060→1.049ms、bench_1k 0.694→0.671 / 1.138→1.081ms、bench_5k 2.151→1.294 / 4.280→1.962ms。変更前 p50 の最大/最小は collector 1.02・bench_1k 1.16・bench_5k 1.12、変更後は 1.01・1.02・1.04 ですべて ≤1.3 で安定。bench_5k 変更後の frameMs p95 5回は 2.227 / 1.962 / 1.838 / 1.904 / 2.184ms で5回とも 6.9ms 未満のため目標「達成」。cpuWorkMs p50 中央値は collector 0.130→0.127、bench_1k 0.468→0.222、bench_5k 2.030→0.711ms。30回すべて exit 0・gpuErrors 0・stderr 空。描画命令数は bench_1k 4,252→92、bench_5k 21,252→209。あわせてモデルの再読み込み安全性を修正（record() 先頭で画像・モデルの確認と再読み込みを1回だけ行い、集める処理と描く処理の間は再読み込みしない）し、robot.glb を 160 回書き換えながら bench_1k を --gpu-debug で実行して exit 0・gpuErrors 0・modelReloads 5・リソース数増加なしを確認。詳細は PR #30 本文。

※ 25 は Sprint 24 先端（85d9b5a）の exe と本ブランチの exe を共通作業フォルダ・同一 `scenes/`・`assets/`・`locales/` で、1920×1080・Release・デバッグなし・600 frames（warmup 120）・交互5回測定したフレーム時間（collector は greedy、bench_1k/5k は idle）。測る直前と直後に nvidia-smi を確認し、GPU 使用率 0%（最初の1回のみ 9%）、VRAM 1873MiB、クロック 210〜2775MHz、ゲーム等の GPU 使用プロセスは無し。変更前→変更後の frameMs p50 中央値 / p95 中央値: collector 0.543→0.538 / 1.136→1.106ms、bench_1k 0.703→0.706 / 1.243→1.232ms、bench_5k 1.302→1.312 / 1.486→1.477ms。p50 最大/最小は変更前 1.04・1.01・1.02、変更後 1.02・1.02・1.02 ですべて ≤1.3 で安定。30回すべて exit 0・gpuErrors 0。描画命令数は collector 54.4、bench_1k 92、bench_5k 209 で不変。ミップ生成によるシーン読み込みの延び（10 回交互計測の中央値、`preloadScene` 全体・括弧内はミップ生成の CPU 時間）: collector 22.95→24.94ms（+1.98ms、2.07ms）、bench_1k 22.90→24.43ms（+1.53ms、2.08ms）、bench_5k 22.80→24.71ms（+1.91ms、2.10ms）。比較画像は `AIEngine/reports/compare/sprint25/` の before/after（collector・bench_1k・近/遠の床と木箱＋XYZ 倍率違いの球＋倍率0＋非一様 glTF の比較シーン）。詳細は PR #31 本文。
※ 25 修正（法線正規化）: `basic.hlsl` の `transformNormal()` が `transformed / (det * tLen)` を返して長さが 1/|det| になっていたため、`ShadowVSMain` の法線押し出し（0.024 のつもり）が倍率 0.42×0.62×0.42 の結晶で 0.219、倍率 0.1 で 24、倍率 3 で 0.00089 になっていた。`transformed / tLen` に `det` の符号だけを掛ける形へ修正し常に長さ 1（押し出し 0.024 ≤ `kShadowCullMargin` 0.05）。`shadow_compare.json`（球・立方体・ひし形 × 倍率 0.05/0.1/0.42/1/3 を床に並べた比較シーン）で `shadow_sprint24.png`（85d9b5a）/ `shadow_before_fix.png`（ea922ed）/ `shadow_after_fix.png` を保存。修正前は小物体の押し出し過大で床全体が影に覆われ、修正後は各物体の影が大きさに一致（Sprint24 vs after meanAbsDiff=0.7745 / 1.919%、before vs after 74.2694 / 93.704%）。`after_collector.png`・`after_bench_1k.png`・`after_compare.png` も修正後の exe で再撮影し、before との image-diff は collector 0.0340 / 0.134%、bench_1k 7.3254 / 20.548%、比較シーン 0.7868 / 2.625%。カリング ON/OFF は比較シーン・影比較シーンの両方で 0 px。HLSL と同式の数値検証（24 行列×6 法線、負の行列式・回転・非一様スケール含む）で長さ誤差最大 1.1e-16・逆転置参照との方向差最大 2.2e-16、鏡像 (-1,1,1) で法線 (1,0,0)→(-1,0,0) を確認。build OK / playtest ALL OK（hash f3dd4c07d56f5920）/ validate 3 シーン＋shadow_compare --strict PASS / portability OK / `--gpu-debug` watch(700)・影比較・play 4s・Studio 4s GPU エラー 0 / WARP bench exit 0。ベンチ数値は修正前実装時点の計測（描画パス・命令数は不変、修正後の再計測は未実施）。

※ 26 は Sprint 25 先端（ea922ed）の exe と本ブランチの exe を、同一の `scenes/`（collector は bloom 0.25 / bloomThreshold 0.85 に更新後）・`assets/`・`locales/` で、1920×1080・Release・デバッグなし・600 frames（warmup 120）・交互5回測定したフレーム時間（collector は greedy、bench_1k/5k は idle）。測る直前・直後に nvidia-smi を確認し、GPU 使用率は全スナップショットで 0%（1回のみ 1%）、VRAM 1876MiB、アイドルクロック 210〜495MHz、他に GPU を使うゲーム等なし。30回すべて exit 0・gpuErrors 0・`msaaSamples=4`。変更前→変更後の frameMs p50 中央値 / p95 中央値: collector 0.544→0.547 / 1.196→1.197ms、bench_1k 0.703→0.723 / 1.197→1.191ms、bench_5k 1.312→1.386 / 1.488→1.554ms。p50 の最大/最小は変更前 1.05/1.02/1.00、変更後 1.05/1.01/1.01 ですべて ≤1.3 で安定。描画命令数（mean）は collector 54.4→66.4、bench_1k 92→104、bench_5k 209→221（+12）。GPU パス別 p50（collector / bench_1k / bench_5k、変更後）: resolve 0.0451 / 0.0543 / 0.0594、bloom 0.0502 / 0.0502 / 0.0522、tonemap 0.0195 / 0.0195 / 0.0205、fxaa 0.0328 / 0.0348 / 0.0369 ms（新ポスト計 0.1476 / 0.1588 / 0.1690 ms は旧 post 0.1464 / 0.1628 / 0.1608 ms とほぼ同等）、opaque 0.2396 / 0.3471 / 0.8141（旧 0.2314 / 0.3308 / 0.7342 ms）、total 0.4035 / 0.5775 / 1.2339（旧 0.3973 / 0.5612 / 1.1500 ms）。※このベンチは Sprint 25 修正取り込み前の c5d66e4 時点の計測（描画パス・命令数は不変、取り込み後の再計測は未実施）。
※ 26 修正（Sprint 25 修正取り込みと比較画像の再撮影）: Sprint 25 ブランチ（ac78a7f、法線押し出し正規化修正・mipTextures 1x1 除外）を merge commit 5893398 で取り込んだ（rebase なし、ドキュメントの競合は両方を残して解決）。比較画像は `AIEngine/reports/compare/sprint26/` の before_* を修正後 Sprint 25 exe（ac78a7f）、after_* をマージ後 exe で撮り直し、diff JSON/PNG も再生成。新しい image-diff（before→after）: collector meanAbsDiff 2.3585 / changed 6.327%（58311 px）、crystal 11.3954 / 24.235%（223354 px）、shadow 0.1438 / 0.037%（341 px）、sky 0.2725 / 0.013%（119 px）、transparent 1.2239 / 4.023%（37072 px）、particles 4.4918 / 10.075%（92847 px）。平均輝度・彩度: collector 27.73/0.451→29.92/0.452、crystal 18.77/0.530→29.47/0.532、shadow 20.51→20.64、sky 38.36→38.63、transparent 18.69→19.90、particles 9.00/0.439→13.77/0.504。merge 後に build OK / playtest ALL OK（hash f3dd4c07d56f5920、628 frames）/ validate collector --strict PASS / portability OK / `--gpu-debug` で watch 700 PASS・play・Studio・bench・WARP bench が GPU エラー 0 を再確認（詳細は PR #33 本文）。詳細は PR #33 本文。

※ 27 は Sprint 26 先端（5418056）から切った `feature/engine-sprint27-resolution-quality`（PR #34）。ウィンドウのリサイズ・枠なしフルスクリーン（F11 / `--fullscreen`）・720p〜4K（`--width/--height`、`WM_GETMINMAXINFO` で 8192² まで許可）、3D のみの内部解像度 50〜100%（HUD/トーンマップ後 LDR/FXAA/オフスクリーン/バックバッファ/読み戻しは出力解像度）、画質プリセット（settings.json の `quality`: low=50%・MSAA1・FXAA OFF・bloom OFF・aniso1・shadow1024 / medium=75%・MSAA1・FXAAシーン・bloom4段・aniso4・shadow2048 / high(既定)=100%・MSAA4・FXAAシーン・bloom6段・aniso8・shadow2048 / ultra=100%・MSAA4・FXAAシーン・bloom6段・aniso16・shadow4096）を実装。既定 high は Sprint 26 exe の collector watch 90 `final.png` と image-diff meanAbsDiff=0.0000（0 px）。リサイズは `Renderer::resize()` が両バッファのフェンス完了を待って `ResizeBuffers`・バックバッファ・`readback_` を再作成し、`SceneGpu::resize()` が解像度依存リソース（`sceneColor_`・`sceneColorMsaa_`・`depth_`・`ldrTarget_`・`bloomMips_[0..5]`・`offscreen_`＋Studio ビューポート SRV）だけを解放・再作成（影マップ・テクスチャ・モデル・メッシュ・HUD・シェーダ/PSO・各バッファ・ヒープ本体は保持）。`watch --bot greedy --frames 700 --window-stress 120 --gpu-debug` で 120 回リサイズ＋フルスクリーン由来 2 回の計 122 `[resize]` 行すべて `resolutionResources=11`・creates-releases=11、最小化→復帰 2 回、fullscreen on/off 4 回、exit 0・PASS 9/9・hash f3dd4c07d56f5920・stderr 空（GPU エラー 0）。外部からのリサイズ後の HUD クリック（内部 50%・起動 1280×720→1920×1080→スタート/再開ボタン）が `[play] start (click)` / `[play] resumed (click)`、F11 実キー切替、`--fullscreen`（1920×1080 PNG）、1080p/4K watch PNG のサイズ、low/medium/high/ultra の `--gpu-debug` watch 700（全 exit 0・hash 同一、high との meanAbsDiff low 1.5701 / medium 0.8723 / ultra 0.0067）、負例 `--internal-res 49`・`--quality foo` の exit 2、Studio `--gpu-debug` 5 秒生存・stderr 空を確認。**GPU 時間表（1080p/1440p/4K × 内部 50/75/100%、bench_1k idle 600 frames warmup 120）は保留（GPU 使用中のプロセス名: League of Legends / LeagueClientUxRenderer）**: 計測前に `TFTClient-Win64-Shipping.exe` が GPU 使用中（34〜41%）で 5 分おきに 6 回待機し、途中で TFT 終了後に League of Legends / LeagueClientUxRenderer が使用開始、30 分経過後も空かず。終了させず参考値のみ記録（9 回すべて exit 0・gpuErrors 0、GPU 使用率 15〜96%・VRAM 3313MiB）: gpuMs total p50/p95 (ms) 1080p 50% 0.276/0.296・75% 0.397/0.402・100% 0.583/1.189、1440p 50% 0.387/0.391・75% 0.626/1.212・100% 1.006/1.775、4K 50% 0.757/1.342・75% 1.592/2.314・100% 3.245/3.688。**性能の合否は未確認**。Studio 設定 UI の実操作と保存は未確認。詳細は PR #34 本文。点検修正: `applyQualityProfile()` が既定 high でシーンの `render.anisotropy`（既定 8 以外）を上書きしていたため、シーンの明示値を優先し、プリセットの異方性はシーンが既定値 8 のときだけ適用するよう修正（木箱を画面内に置いた比較シーンで anisotropy 1 vs 16 の image-diff が 0 px → meanAbsDiff 0.0500 / 815 px、既定 collector 画像は Sprint 26 比 0 px のまま、playtest ALL OK・hash f3dd4c07d56f5920）。追記（2026-12-25）: `origin/feature/integrate-sprint21-26`（de5e074、#25〜#33 と #32 パーティクル重力・抗力・フェード・#27 CI を含む）を merge commit `67e7e24` で取り込んだ（競合は AGENTS.md / llms.txt / basic.hlsl の 3 か所、ドキュメントは両方残し basic.hlsl の transformNormal は unit 方式を採用、.github/workflows/ci.yml は未編集で merge のまま）。パーティクルの gravity/drag と `buildDrawList` の `(1-t)^2` フェード、位置補間、`emissiveIntensity` が共存することをコードで確認。merge 後も build OK / playtest ALL OK（hash f3dd4c07d56f5920、628 frames）/ validate collector --strict PASS / portability OK / `--gpu-debug` watch 700 PASS・watch 90 不合格メッセージのみ・bench 30 frames・WARP bench 10 frames・Studio 5 秒・play 3 秒で GPU エラー 0。`watch` は `--quality`/`--internal-res` 未指定なら `high`/100% に固定（`settings.json` の画質設定を読まない、`play` は従来どおり `settings.json`。commit `b1bec2a`）: テスト cwd の settings.json low/50 で watch 既定 preset=high internalRes=100%、--quality medium→75%、--internal-res 60→internal=768x432、play は preset=low internalRes=50% を確認。merge 後の collector watch 90 は #32 の粒変化で Sprint 26 比 meanAbsDiff 0.1375 / 1882 px（0.204%、bbox [824,238,1029,323]、パーティクル領域）。GPU 時間表は merge 後の再試行（2026-12-25 19:01〜19:32、5 分おき 6 回・最大 30 分）でも `TFTClient-Win64-Shipping.exe` が GPU 使用中（32〜40%・約 3.4GiB）で空かず、終了させず**保留（GPU 使用中: TFTClient-Win64-Shipping.exe）・性能合否は未確認**のまま（参考値は初回計測の値）。

※ 28 は Sprint 27 先端（ecb0a28）から切った `feature/engine-sprint28-shadows`（PR #35）。太陽光の影を最大 4 カスケードの `Texture2DArray`（R32_TYPELESS、DSV はカスケードごとの単一スライス 4 個、SRV は R32_FLOAT アレイ）に変更。プリセットは low = 2 × 1024²、medium = 3 × 2048²、high = 4 × 2048²、ultra = 4 × 4096²（README の表も更新）。ライトビューは太陽方向 * 300 に固定し、カメラ near 0.1〜far 250 を実用分割 λ=0.65（4 枚時 22.36 / 47.02 / 88.62 / 250 m）、各カスケードの部分視錐台をライト空間へ移して正方形オルソ範囲を求め中心をテクセル単位 `floor(center/texel+0.5)*texel` にスナップ、奥行きは太陽側へ 150 拡張、奥行きバイアスはワールド 0.16 m 相当をカスケードごとに正規化。スプリット手前 15% の帯で次カスケードと smoothstep ブレンド（次カスケードの部分視錐台も帯の分だけ手前から開始）。比較サンプラ `s1` を使った 3×3 `SampleCmpLevelZero` PCF。Frame 定数は `lightViewProj[4]` + `cascadeSplits[4]` / `cascadeParams[4]` / `cascadeBias[4]` を加えてちょうど 256 float（`static_assert(sizeof == kFrameCbFloats*4)` と 256 バイト境界、HLSL `cbuffer Frame` と同順）。ルートシグネチャ v6（49 DWORD）に param11 ルート定数 `b7`（アクティブスライス番号）を追加、`ShadowVSMain` は `gLightViewProj[gShadowCascade]`。投射体は先に収集し、カスケードごとのライト側 6 平面で境界球カリング（マージン 0.05）して画面外の物の影も保持。インスタンスバッファは影領域を 4 × 16384 に拡張。`--no-cull` はカメラと全カスケードのカリングを無効化。検証: build OK / playtest ALL OK（hash f3dd4c07d56f5920・628 frames）/ validate collector --strict PASS / portability OK（80 files）/ `--gpu-debug` watch 700 PASS exit 0・stderr 空、watch 90 は不合格メッセージのみ、プリセット low/medium/high/ultra watch 90 すべて GPU エラー 0、WARP bench 10 frames exit 0 gpuErrors 0、play 3 秒・Studio 5 秒生存・stderr 空。カリング ON/OFF（`--no-cull`）の image-diff は collector 700・bench_1k watch30・bench_5k watch30・offscreen_caster（カメラ後方の壁の影が見える床に落ちる）すべて 0.0000（0 px）。連続 30 枚（入力 x=0.05 で 0.35 m/s 相当、frame_00030〜00059）の影の縁は 651.678→642.611 px、3 次フィット残差 RMS 0.011 px・最大 0.022 px、フレーム間差 -0.342〜-0.279 px、2 次差分 RMS 0.033 px・最大 0.061 px、床平均輝度 std 0.039 で安定。`cascade_boundary` シーンで境目をまたぐ影の床 25 列の平均輝度 42.6〜44.6、段差なし。Sprint 25 `shadow_compare.json` の前後差分は meanAbsDiff 0.0963 / 906 px（影の縁のみ）で倍率 0.05〜3 の影の大きさが物体と一致（0.05 は約 1 px の影）。前後画像は `reports/compare/sprint28/` に `before_/after_{near,far,diagonal_sun,offscreen_caster,cascade_boundary,shadow_scale,collector}.png`、diff JSON、解析スクリプトと数値を保存（git 対象外）。ベンチ（1920×1080・Release・high・デバッグなし・600 frames・warmup 120・before/after 交互 5 回の中央値、各計測の直前・直後に nvidia-smi で GPU 使用率 0〜1%・VRAM 1996 MiB・他プロセスなし、30 回すべて exit 0・gpuErrors 0）: frameMs p50/p95 は collector 0.5423→0.6080 / 1.1801→1.1595、bench_1k 0.7227→0.9457 / 1.1653→1.2820、bench_5k 1.3828→2.2014 / 1.5497→2.4404。frame p50 の最大/最小は変更前 1.099 / 1.025 / 1.004、変更後 1.046 / 1.020 / 1.030 で安定。gpuMs total p50 は collector 0.4035→0.4649、bench_1k 0.5786→0.7987、bench_5k 1.2288→2.0634（+0.0614 / +0.2202 / +0.8346 ms）。増加分の主因は shadow p50（0.0113→0.0481 / 0.0655→0.2263 / 0.2386→0.9810、+0.0369 / +0.1608 / +0.7424 ms）と opaque p50（0.2396→0.2642 / 0.3482→0.4055 / 0.8120→0.9011、+0.0246 / +0.0573 / +0.0891 ms、比較サンプラ PCF とブレンド分）。transparent / resolve / bloom / tonemap / fxaa / hud は ±0.001 ms 以内。cpuWorkMs p50 は 0.1187→0.1343 / 0.2089→0.3468 / 0.7064→1.6672 ms、draws mean は 66.4→146.8 / 104→188 / 221→305。未確認: Studio GUI の影設定操作（プリセットのみ、プレビューは high 相当）、RTX 4060 Ti 以外の実機、ultra の 4096² × 4（約 256 MB）、解像度・プリセット別の追加計測。制限: カスケード最大 4 枚、ローカルライトの影は未対応、遠カスケードは近景より粗い。

※ 29 は Sprint 28 先端（81934c4）から切った `feature/engine-sprint29-ssao-ibl`（PR #36）。MSAA とは別の 1 サンプル深度 `depthLinear_`（`R32_TYPELESS` / DSV `D32_FLOAT` slot 5 / SRV `R32_FLOAT`）への深度プリパス（`DepthVSMain`）と、その深度を使うハーフ解像度 SSAO（`SsaoPSMain`、`aoTarget_` R8_UNORM、RTV slot 9、法線は深度隣接、16 サンプル回転半球、既定 `render.ao=0.6`・`aoRadius=0.8`・バイアス 0.035m）を追加。AO は旧 IBL / HDR 環境マップの拡散・スペキュラ項のみに乗算し、太陽・ローカルライトの直接光と発光には掛けない。半透明・粒子は `aoEnable=0` で AO 対象外。環境マップは素材を追加せず、`render.environmentMap=true` のシーンだけで `fogColor`/`ambient`/`sunDir`/`sunColor`/`sunIntensity` から CPU 生成（スペキュラ 64²×5 ミップ GGX 32 サンプルプリフィルタ、照射 16² コサイン 64 サンプル、BRDF LUT 64² split-sum）し、`R16G16B16A16_FLOAT` でフレームスロットごとに保持（`srvHeap_` 予約 4..23、`kDynamicSrvStart=24`）。空設定の FNV ハッシュが変わったときだけ再生成し、古いキューブは `retiredEnv_` としてフェンス完了後に解放。シーン JSON に `ao` / `aoRadius` / `environmentMap` / `environmentIntensity` を追加（parse/save/validate/Studio UI）、`QualityProfile` に `ao` / `environmentMap` を追加して `low` は両方 OFF。`kFrameCbFloats` を 320 float（1280B、`invViewProj` / `screenParams` / `aoParams` / `envParams` + 36 padding）に拡張し、ルートシグネチャ v7（50 DWORD）に param12 の `t7..t11` テーブルと静的サンプラ `s2` を追加。RTV ヒープ 10 個・DSV 6 個、タイムスタンプ 22 個（11 パス×2、`depth`/`ao` 追加）、`liveResolutionResources()` は msaa4 で 13・msaa1 で 12。検証: build OK / playtest ALL OK（hash `f3dd4c07d56f5920`・628 frames）/ validate collector・bench_1k・bench_5k --strict PASS / portability OK（80 files）/ `--gpu-debug` watch 700 PASS exit 0 stderr 空、watch 90 不合格メッセージのみ、内部 50%・75% watch 90 GPU エラー 0、`--quality medium`（msaa1・75%）watch 700 PASS hash 同一 GPU エラー 0、`--quality low`（msaa1・AO/env OFF）watch 90 GPU エラー 0、`--window-stress 120` watch 700 PASS・全 resize `resolutionResources=13`、WARP bench 10 frames exit 0 gpuErrors 0、play 4 秒・Studio 6 秒生存、負例 4 種 exit 1。前後画像は `reports/compare/sprint29/before_/after_{metal,corners,shadow,collector,bench_1k}.png` と diff JSON/PNG（meanAbsDiff 2.0378 / 4.2945 / 2.2783 / 1.1521 / 0.1312、平均輝度・彩度に暗転・白飛び・脱色なし）。ベンチ（1920×1080・Release・high・600 frames・warmup 120・交互 5 回中央値、各計測前後 nvidia-smi: GPU 使用率 0〜2%・VRAM 2005 MiB・他プロセスなし、30 回 exit 0・gpuErrors 0）: frameMs p50/p95 collector 0.6048→0.7764 / 1.1482→1.1814、bench_1k 0.9665→1.2172 / 1.2696→**1.3741**、bench_5k 2.1961→2.7233 / 2.4148→2.9731。gpuMs total p50 +0.1751 / +0.2642 / +0.5233（collector / 1k / 5k）。追加パス p50: depth +0.0133 / +0.0850 / +0.2796、ao +0.1659 / +0.1812 / +0.2171、opaque -0.0061 / -0.0072 / +0.0236。frame p50 max/min before 1.014 / 1.033 / 1.003、after 1.017 / 1.009 / 1.009。**画質 high の bench_1k 1080p frameMs p95 1.3741ms ≤ 6.9ms を達成**。未確認: Studio の新規 AO/環境マップ UI 操作・保存、RTX 4060 Ti 以外の実機、WARP は smoke のみ。制限: SSAO ハーフ解像度、環境マップ 64²×5 ミップ、外部 HDR 素材・SSR・TAA・自動露出・ローカルライト影は未対応。

※ 34 は origin/main から切った `feature/engine-sprint34-quality-fixes`。origin/main に未取り込みだった PR #43（origin/feature/anim-followups）を merge commit 07a23b7 で取り込んだ（先にマージする PR: #43）。同じブランチで Sprint 28〜33 の見た目の不具合 3 点を別コミット（3283006 = 影 extent、27c1053 = SSAO ぼかし、20b35e6 = アニメ描画時刻）で修正した。影 extent は 8 隅 AABB をやめ視錐台スライスの外接球半径から求め `kShadowExtentQuantum = 1/16` に切り上げ（60 フレーム回転テストで texel が変更前 1.0468 倍変動→変更後完全一定、影の縁の 5 次フィット残差 RMS 1.340px→0.0354px）。SSAO は `aoBlurTarget_`（R8_UNORM、RTV10、t12）を追加した深度対応の横・縦 2 パスぼかし＋深度対応アップスケール（ルートシグネチャ param12 は `t7..t12` の 6 記述子、予約 SRV 4..27、`kDynamicSrvStart=28`、RTV 11 個、`liveResolutionResources()` 14/13）。平らな壁帯の AO 標準偏差 0.01829→0.00888、床帯 0.02410→0.00826、浮いた箱のシルエット外側リング AO 1.0000 のまま。アニメーションは `prevTime` を追加して `renderTime = lerp(prevTime,time,alpha)` を `animClock`/`animOutgoing` の clock・blend に使い、切替直後は経過時間を 0 以上にクランプ（alpha=1 は従来と完全一致、`stateHash=f3dd4c07d56f5920` 不変、alpha 0/0.25/0.5/0.75/1 のスキニング頂点 RMS 0.00108672/0.00108774/0.00108876/0.00108979）。検証: build OK / playtest ALL OK / validate collector --strict PASS / portability OK / `--gpu-debug` watch 700 PASS exit 0 stderr 空 / watch 90 不合格メッセージのみ / low・medium watch 90 GPU エラー 0 / `watch --window-stress 120 --gpu-debug` exit 0 stderr 空・122 `[resize]` 行すべて `resolutionResources=14`（最終 creates 1722・releases 1708）/ WARP bench 10 frames exit 0 gpuErrors 0 / play 4 秒・Studio 6 秒生存 stderr 空。変更前後画像は `AIEngine/reports/compare/sprint34/`（before/after collector・bench_1k・bench_5k、影回転 60 枚、SSAO ON/OFF と拡大 PNG、anim iso）。origin/main exe と before_* は collector/bench_1k/bench_5k で 0 px。点検の比較相手 origin/main との差分は collector meanAbsDiff 0.0052（0 changed px）/ bench_1k 0.2053（533 px）/ bench_5k 0.2608（842 px）。**ベンチ（1920×1080・Release・high・600 frames・warmup 120・before/after 交互 5 回、collector greedy / 1k・5k idle、30 回すべて exit 0・gpuErrors 0・stderr 空、変更前後で resolutionResources 13→14、draws 170.7→173.2 / 222→224 / 339→341）は、計測中 `TFTClient-Win64-Shipping.exe`（+ `Riot Client.exe`）が GPU を使用し続け（前後スナップショット 30/30 で使用中、5 分おき最大 30 分待っても空かず、終了させない）、「保留（GPU 使用中のプロセス名: TFTClient-Win64-Shipping.exe / Riot Client.exe）」・性能の合否は未確認**。参考値（中央値、変更前→変更後）: frameMs p50/p95 collector 1.3039→1.4355 / 3.7234→3.7940、bench_1k 1.9202→2.0615 / 4.1569→4.3932、bench_5k 4.0638→4.2310 / 6.3503→6.4794。gpuMs total p50 +0.1321 / +0.1367 / +0.1249（ao +0.0666 / +0.0328 / +0.0461、opaque +0.0855 / +0.1055 / +0.2401、shadow -0.003 / -0.036 / -0.142、その他ほぼ不変）。**Sprint 27 で保留した 1080p/1440p/4K × 内部 50/75/100% の再測定も同じ理由で保留（TFTClient-Win64-Shipping.exe / Riot Client.exe 使用中、GPU 使用率 24〜82%・VRAM 3473 MiB）・性能合否は未確認**。参考値 gpuMs total p50/p95 (ms): 1080p 50% 1.038/4.074・75% 1.406/4.705・100% 1.812/5.186、1440p 50% 1.307/4.400・75% 1.822/5.048・100% 2.565/5.755、4K 50% 2.033/5.230・75% 3.135/6.052・100% 4.686/7.219（9 回すべて exit 0・gpuErrors 0・resolutionResources=14・draws 224）。詳細は PR 本文と `AIEngine/reports/compare/sprint34/` の各 JSON を参照。

※ 35 は Sprint 34 先端（`feature/engine-sprint34-quality-fixes` 234a1b0）から切った `feature/engine-sprint35-many-lights`（PR #46）。ローカルライトを Frame 定数 CB の固定配列（`lightPos/lightColor/lightDir/lightCone[8]`）から `StructuredBuffer<LightData>`（`t13`、64 バイト/灯）へ移行し、`kFrameCbFloats` を 320→192 float（768 バイト×4 スロット、160 float 使用 + 32 padding、256 バイト境界維持）、`FrameConstants` 末尾に `lightParams[4]`（x=有効ライト数、y=32 タイル列、z=18 タイル行、w=タイル上限 128; 0 はフォールバック）を追加。C++/HLSL の並びは一致。`kMaxSceneLights=256`（validate・Studio 表示も追随）、`kMaxLightsPerTile=128`。画面を 32×18 の 2D タイルに分け、CPU が `record()` 冒頭で各タイルの 4 側面錐台とライト球（range×1.001+0.01）を保守的判定して `t14`（タイル情報 8B）・`t15`（uint インデックス 4B）のリストを作成、`PSMain` は `evalLocalLight()` で自タイルリストだけを評価。1 タイルでも 128 灯を超えたフレームは `gLightParams.w=0` で全 activeLights（<=256）の総当たりフォールバックに切替（ライトを落とさず区切り模様なし）。root signature v8（50 DWORD のまま、param12 の table を `t7..t15` 9 本へ拡張、`kExtraSrvPerSlot=9`、予約 srvHeap_ 4..39、`kDynamicSrvStart=40`）。`bench` レポートに `lighting`（activeLights/tileReferences/maxLightsInTile/overflowTiles/overflowCandidates/fallbackUsed）を追加。`tools\make_bench_scenes.ps1` に固定シードの `Make-LightsScene` を追加し `scenes\bench_lights.json`（128 灯・35 entities）を生成（bench_1k/5k は不変差分なし）。検証: build OK / playtest ALL OK（hash f3dd4c07d56f5920・628 frames）/ validate collector・bench_lights --strict PASS / portability OK（81 files）/ `--gpu-debug` watch（collector 90、bench_lights 30、overflow200 10）GPU エラー 0 / play 4 秒・Studio 6 秒生存 stderr 空 / WARP bench 10 frames exit 0 gpuErrors 0。画像: collector/bench_1k/bench_5k before→after 0 px、features8（humanoid+glass+8灯）・dark8 の 100/50/75% 0 px、参照（全ライト総当たり）vs tiled は lights40 100/50/75%・bench_lights 128 灯（maxLightsInTile=68, overflowTiles=0）・resize stress 23 PNG すべて 0 px。overflow200（200 灯集中）は activeLights=200, maxLightsInTile=128, overflowTiles=218, overflowCandidates=11274, fallbackUsed=true、参照と 0 px・GPU エラー 0。lights257 は validate max 256 error で exit 1。変更前後画像・diff・計測 JSON は `AIEngine/reports/compare/sprint35/`（git 対象外）。**ベンチ（1920×1080・Release・high・デバッグなし・600 frames・warmup 120・before/after 交互 5 回 = 40 回、全回 exit 0・gpuErrors 0・stderr 空、draws collector 173.2 / bench_1k 224 / bench_5k 341 / bench_lights 274 で同数）は、2026-12-27 01:56〜02:27 に 5 分おき最大 30 分 nvidia-smi を確認したが `TFTClient-Win64-Shipping.exe`（01:56〜02:07）→ `LeagueClientUxRender.exe` / `League of Legends.exe`（02:12〜02:27、+ `Riot Client.exe`）が GPU を使用し続け（全 40 回の前後スナップショットで使用中、使用率 16〜98%、VRAM 約 3.3〜3.6 GiB、終了させない）、「保留（GPU 使用中のプロセス名: League of Legends.exe / LeagueClientUxRender.exe / Riot Client.exe）」・性能の合否は未確認**。参考値（中央値、変更前→変更後）: frameMs p50/p95 collector 1.0171→1.0392 / 1.8545→1.9087、bench_1k 1.7146→1.6776 / 2.5223→2.5228、bench_5k 3.7425→3.8154 / 4.9706→4.9891、bench_lights（before は旧実装で先頭 8 灯のみ）1.0282→1.9694 / 1.8102→2.7317 ms。gpuMs total p50 collector 0.7583→0.7803、bench_1k 1.3169→1.2882、bench_5k 3.5287→3.5528、bench_lights 0.7455→1.6476 ms。bench_1k 参考 p95 2.5228ms は 6.9ms 未満だが保留のため合格判定しない。初期目標「画質 high の bench_1k 1080p frameMs p95 ≤6.9ms」は参考値では満たすが、GPU 使用中のため**未確認**。未確認: Studio GUI 操作、RTX 4060 Ti 以外の実機、GPU が空いた状態での性能。制限: ローカルライト影は未対応、上限超過フレームは総当たりで負荷増。

※ 36 は Sprint 35 先端（`feature/engine-sprint35-many-lights` 786a421）から切った `feature/engine-sprint36-skeletal-animation`。**先に計測**: 固定シードの `tools\make_bench_scenes.ps1`（`Make-AnimScene`）で `scenes\bench_anim_1/10/50/100.json`（`humanoid.glb` を 1/10/50/100 体、1 体ずつ別の `anim.start`・`speed`・Idle/Walk）を作り、変更前（Sprint 35 先端 exe）の 100 体 1920×1080・high を計測: frameMs p50/p95 4.199/5.967ms、cpuWork p50 2.221ms、gpuMs total p50 3.942ms（shadow 2.2723 / opaque 0.7557 / depth 0.5407 / ao 0.2048 / resolve 0.0492 / bloom 0.0512 / tonemap 0.0195 / fxaa 0.0317）、描画命令 4,835（うち影 3,200）・三角形 626,933。**CPU 1 スレッドの頂点変形と、4 影カスケードすべてへの 800 ドロー×4 が主因**だった。対策は (1) キャラクターカリング（カメラとカスケード別、全クリップ・フェード・固定パーツを含む保守的境界球、どこにも入らなければ姿勢評価・変形・描画を省略、`--no-cull` ON/OFF 0 px）、(2) GPU コンピュートスキニング（`SkinCS` 64 スレッド、キャラクターごとに 1 回だけ変形し `t18` の `StructuredBuffer<SkinVertex>` を全影カスケード・深度プリパス・メインで共有、骨行列はフレームスロット別 UPLOAD パレット、`SkinVSMain/SkinShadowVSMain/SkinDepthVSMain` は GPU スキン専用 PSO にして非スキン経路のシェーダ/PSO は不変、上限 524,288 頂点/8,192 骨は超過キャラクターを明確なメッセージでスキップ）、(3) `--cpu-skin` で従来の CPU 変形経路を比較用に維持（変更前 exe と 0 px）。ルートシグネチャはグラフィックス 13 パラメータ・50 DWORD のまま（param12 を `t7..t15` + `t18` の 10 記述子/スロットへ拡張、予約 SRV 4..43、`kDynamicSrvStart=44`）、コンピュート専用 `skinRootSig_`（`t16`/u0/`t17`/`b8`、10 DWORD）を分離。100 体の `cpuPrepareMs` p50 0.183ms・dispatch 記録 0.031ms に対し GPU 0.830ms・描画記録込み cpuWork 0.449ms で、**骨計算（CPU）は主因ではない**ため項目 3（毎フレーム確保の削減・クリップ名の番号化）は行っていない。**変更後**（同じ 100 体）: frameMs p50/p95 **0.972/1.511ms**（目標 p95 ≤ 6.9ms を達成、5 回すべて 1.27〜1.74ms）、cpuWork p50 0.449ms、gpuMs total p50 0.830ms（shadow 0.1116 / opaque 0.3584 / depth 0.0113 / ao 0.1997 / resolve 0.0492 / bloom 0.0512 / tonemap 0.0195 / fxaa 0.0317）、draws 83・三角形 621,713。50 体 p95 3.369→1.249、10 体 1.566→1.302、1 体 1.142→1.257ms。アニメーションの無い collector / bench_1k / bench_5k は frameMs p50/p95 0.880/1.485→0.871/1.585、1.325/1.905→1.319/1.889、2.945/4.450→2.942/4.349ms（GPU total p50 0.757→0.748 / 1.211→1.211 / 2.779→2.788、描画命令・三角形数同一、画像 0 px）。検証: build OK / playtest ALL OK（hash f3dd4c07d56f5920・628 frames）/ validate collector・bench_1k・bench_5k・bench_lights・bench_anim_1/10/50/100 `--strict` PASS / portability OK（85 files）/ `--gpu-debug` 付き watch・bench・play・Studio・WARP すべて GPU エラー 0。固定パーツ付きモデル＋フェード途中再切替シーンで CPU 経路 vs 変更前 exe 全フレーム 0 px、GPU vs CPU は転置バグで大きな差（修正後は下記のとおり最大差 52・差>30 最大 1 px/100 フレーム）、カリング ON/OFF 0 px、フェード途中セーブ→再開 0 px。上限: 260 体 `--no-cull` で 248 体変形・12 体スキップ、8,193 関節 GLB で 1 体スキップ、いずれも明確なメッセージ・exit 0・GPU エラー 0。モデル再読み込み: 87 回書き換え中 3000 frames `--gpu-debug` で exit 0・stderr 空・modelReloads 4・modelResources 1・textureResources 3・srvSlotsInUse 0・resolutionResources 14。ベンチは 1920×1080・Release・high・デバッグなし・600 frames・warmup 120・before/after 交互 5 回（全 70 回 exit 0・stderr 空・gpuErrors 0、前後 140 回の nvidia-smi でゲーム等の他 GPU プロセスなし、VRAM 約 1.7〜2.7 GiB）。変更前後画像・差分 JSON は `reports/compare/sprint36/`（git 対象外）。未確認: Studio GUI のスキン付きシーン操作（起動・`--gpu-debug` 生存のみ）、RTX 4060 Ti 以外の実機（WARP は煙テストのみ）。制限: ブレンドツリー/IK/モーフ/ルートモーションは未対応、キャラクター上限超過はキャラクター単位でスキップ。**点検修正（2026-12-27）**: 影パスと深度プリパスが `srvHeap_` と per-slot param12 テーブル（`t18`）をバインドしておらず、GPU スキン影が未定義のルートテーブルを読んでいた（フレーム 1 で影が欠け、以降も前フレームのスロットを読む可能性）。`gpuSkinInstances` が非空のとき両パスで明示的にバインドするよう修正し、`--gpu-debug`/`--warp`/play/Studio すべて GPU エラー 0、`--no-cull` 0 px、セーブ再開 0 px、80 回前後のモデル再読み込みでリソース増加なしを再確認。点検修正後の再測定（1920×1080・Release・high・600 frames・warmup 120・GPU 空き状態・交互 5 回・前後 nvidia-smi で他の GPU 使用プロセスなし）: bench_anim_100 frame p50/p95 4.073/6.230→1.013/1.561ms（after 5 回すべて ≤2.105ms、GPU total p50 3.911→0.912、shadow 2.263→0.1546 / depth 0.5407→0.0338 / ao 0.214→0.1976 / opaque 0.7567→0.3707 / resolve 0.0522 / bloom 0.0512 / tonemap 0.0195 / fxaa 0.0317、draws 4,835→83）、非アニメーション collector 0.903/1.209→0.912/1.255、bench_1k 1.289/1.562→1.289/1.512、bench_5k 2.902/3.332→2.920/3.307ms（GPU total p50 0.761→0.763 / 1.112→1.102 / 2.766→2.769、画像 0 px）。**GPU 骨パレット転置読みの修正（2026-12-27、重大）**: `basic.hlsl` の `StructuredBuffer<float4x4> gSkinBones` は `#pragma pack_matrix(row_major)` の影響を受けず、C++ が row-major で書いた骨行列を転置して読んでいた（腕が肩から離れ、影・深度も同じ崩れ方）。`struct SkinBone { row_major float4x4 m; };` + `StructuredBuffer<SkinBone>` にして `gSkinBones[ji].m` で読み、C++ 側は転置せず不変。`StructuredBuffer<float4x4>` の他の直接使用はなし（`gInstances` は `InstanceData` 構造体、`gLights`/`gLightTiles`/`gLightTileIndices`/`gSkinSource`/`gSkinOutput`/`gSkinnedVertices` は非行列）。**修正前の再現**: 比較用 exe で `bench_anim_100` final は GPU vs CPU が差>30 画素 6,872・最大差 196（120 フレーム全走査では最大差 221・差>30 最大 7,026）、`bench_anim_1/10/50` は同 174/1,682/5,159 画素・最大差 157/216/221、`test_anim_prop` 100 フレームは 246 画素・最大差 193（全フレームで差>30 あり）。**修正後**（120 フレームの `bench_anim_1/10/50/100` と 100 フレームの `test_anim_prop` 全走査）: 最大差 24/87/94/94・52、差>30 画素は最大 0/4/4/4・1 px（`bench_anim_1` は 0、他は離散したシルエット輪郭の 1 px のみで 8 近傍に隣接なし。例: `bench_anim_100` frame55 (545,228) 差 94、frame73 (441,261) 差 56、`test_anim_prop` frame43 (578,263) 差 52 を 10 倍拡大して確認）、平均差最大 0.000034/0.000128/0.000233/0.000324・0.000081。至近接アップ（orbit distance 6 / fov 22、人物高 569 px > 360 px）の Idle/Walk/フェード途中（frame42・blend 0.5）: GPU vs CPU 最大差 24/3/9・差>30 0 px（修正前は 22,025/31,422/22,793 px・最大差 215/223/210 で腕が離れる）、影つき至近接（Idle/Walk/フェード途中）は最大差 1/4/1・差>30 0 px（修正前 22,492/36,980/24,296 px・最大差 202/205/203）、AO ON（深度プリパス入り）は最大差 4・差>30 0 px（AO ON/OFF は最大差 40・平均 0.425 で深度プリパスが効いていることを確認）。GPU vs CPU の CPU 経路は修正前 exe と不変。**最終 exe の再測定（2026-12-27 05:30〜06:00、7fc52c1）**: 開始直前は GPU 空き（util 2〜6%）で 1080p 50% の 5 回中央値（frameMs p50/p95 0.7217/1.1962ms、gpuMs total p50/p95 0.5775/0.6175ms、draws 224、resolutionResources 14、exit 0・gpuErrors 0）と 1080p 75% の 2 回（frame p50 1.0165/1.0119ms、gpu total p50 0.8561/0.8540ms）を取得したが、05:30:09 に `blender.exe` が使用開始し、5 分おき最大 30 分待っても `PathOfExileSteam.exe` / `blender.exe` が GPU 使用中（55〜100%・VRAM 4.6〜7.1 GiB、終了させない）で空かず。残りの解像度条件と `bench_lights` / `bench_anim_100` / `collector` / `bench_1k` / `bench_5k` の最終 exe 5 回中央値は「保留（GPU 使用中のプロセス名: PathOfExileSteam.exe / blender.exe）」・性能合否は未確認（8 章も更新）。**Sprint 36 修正2（2026-12-27、別コミット）**: (a) クロスフェード終了の旧クリップ破棄を `time >= fadeStart+fadeDur` から `prevTime >= fadeStart+fadeDur` に変更（描画補間区間 [prevTime,time] がフェード末を過ぎてから外す）。fade 0.37 の `close_fade_37` を `play` で計測したプローブでは、修正前は frame53 alpha 0.333 renderTime 0.8722 で blend=1.0000 / outgoing=0 と早期にスナップ、修正後は frame53 alpha 0.013 renderTime 0.8669 で blend=0.9916 / outgoing=1 のまま補間され frame54 で blend=1.0000・outgoing=0（renderTime がフェード末 0.87 を過ぎてから破棄）。`alpha=1` の watch 画像は `test_anim_prop` 100 フレームで変更前 exe と 0 px、`--save-state`（frame55 の旧クリップ残りを含む新セーブ・frame42 のフェード途中・frame55 の旧形式セーブ）→ `--load-save` 再開は全 45/58/45 フレーム 0 px、playtest の `stateHash` は `f3dd4c07d56f5920` のまま。(b) カスケード影の外接球を `sphereCenterDist = min(0.5*(sliceNear+sliceFar)*(1+scaleSq), sliceFar)`、`sphereRadius = sqrt(max(sliceNear^2*scaleSq+(sliceNear-c)^2, sliceFar^2*scaleSq+(sliceFar-c)^2))` に変更。fov50・16:9 で extent がカスケード 1/2/3 で 5.73% / 8.42% / 3.70% 縮小（fov60・16:9 は 13.31% / 16.52% / 10.49%）。回転カメラ 60 フレームのプローブで 4 カスケードすべて extent が単一値（ratio 1.0、42.625 / 89.5 / 168.625 / 475.625、修正前 42.625 / 94.9375 / 184.125 / 493.875）を確認。collector/bench_1k/bench_5k の画像差分は平均 0.0043 / 0.0292 / 0.0600（最大 19 / 64 / 51、影の輪郭のみ、meanAbsDiff 0.0043/0.0292/0.0600）。build OK / playtest ALL OK / validate collector --strict PASS / portability OK。

---

## 9. Sprint 21〜36 の結果まとめと、測定で分かった次の課題

### 結果のまとめ（ベース PC: i7-13700F / RTX 4060 Ti / 1920×1080・Release・high・デバッグなし、600 frames・warmup 120 の中央値。Sprint 34〜35 と Sprint 36 最終 exe の再測定は他プロセスが GPU 使用中のため保留・参考値）

| Sprint | 内容 | 結果（特記なきは 1920×1080・Release・high） |
|---|---|---|
| 21a | GPU デバイス共通化・高性能 GPU 選択・`--gpu-debug`・`--warp` | デバッグレイヤーのエラー 2 件（ID 527 / 921）を修正し全モードで 0 件。GPU 名をログ/レポートへ |
| 21b | GPU タイムスタンプ・`bench`・負荷シーン・F3 | `frameMs`/`cpuWorkMs`/`gpuWaitMs`/`presentMs`/パス別 `gpuMs` を計測可能に。collector p95 3.912ms |
| 22 | 高 FPS 化（計算と描画の分離・補間） | `play` を実時間アキュムレータ＋補間へ。collector p50 0.588→0.535ms（当時）。30/60/144/無制限で移動距離一致 |
| 23 | 毎フレームの無駄取り・アセットハンドル・SRV 再利用・シェーダ HMR | bench_5k が 203ms 台 → 4.2ms 台（当時、不安定）。再読み込み時のリソース再利用を実装 |
| 24 | フラスタム/影カリング・インスタンシング | bench_1k p95 1.138→1.081ms、bench_5k 4.280→1.962ms（目標 6.9ms 達成）、bench_1k draws 4,252→92。カリング ON/OFF 0 px |
| 25 | ミップマップ・異方性・法線の逆転置変換 | 見た目のちらつき・非一様スケールの法線を修正。シーン読み込み +1.5〜2.1ms（ミップ生成）。性能は同等 |
| 26 | HDR 描画（R16G16B16A16_FLOAT）・ブルーム・トーンマップ分離 | HDR 化しても frameMs ほぼ同等（collector 1.196→1.197ms 当時）。発光と HDR ブルームを導入 |
| 27 | 可変解像度・内部解像度 50〜100%・画質プリセット・フルスクリーン | リサイズ/最小化/4K 対応。Sprint 36 exe 再測定は GPU 使用中（PathOfExileSteam.exe / blender.exe）で保留・性能合否未確認。クリーン取得の 1080p 50% 5 回中央値: frame p50/p95 0.7217/1.1962ms、gpu total p50/p95 0.5775/0.6175ms、draws 224 |
| 28 | カスケードシャドウ（1〜4 枚、テクセル安定化、PCF） | 影 p50 +0.037/+0.161/+0.742ms（collector/1k/5k）。遠近の影品質向上、影揺れなし |
| 29 | 深度プリパス・SSAO・HDR 環境マップ IBL | collector 1.148→1.181ms、bench_1k p95 1.270→1.374ms（目標 6.9ms 未満を達成）、AO は環境光のみ |
| 30 | フロー効果音アクション | `action: "sound"` で効果音イベントを発行。性能影響なし |
| 31 | Studio 移動ギズモ | XY/YZ 面の軸ドラッグでエンティティ移動。性能影響なし |
| 32 | スキン付き glTF（CPU スキニング・1 クリップ） | `humanoid.glb` の Idle/Walk 再生。フレーム時間は本格的な多人数負荷は Sprint 36 で計測 |
| 33 | 実行時クリップ切替・クロスフェード・セーブ復元 | フロー `action:"anim"`、フェード途中再切替、`animOverrides` 保存。再開一致 |
| 34 | 品質修正（影 extent・SSAO ぼかし・アニメ補間時刻） | 影 texel がカメラ回転で不変（残差 RMS 1.34→0.035px）、SSAO 帯 std 約半減。Sprint 36 で影外接球を sliceFar 制限にして extent 5.73/8.42/3.70% 減・回転 60 フレーム全カスケード単一値、フェード終了破棄を prevTime 判定にして補間スナップ解消（alpha=1・セーブ再開 0 px）。ベンチ再測定は GPU 使用中（PathOfExileSteam.exe / blender.exe）で保留・性能合否未確認 |
| 35 | 多数のライト（StructuredBuffer + 32×18 タイルカリング、最大 256 灯） | 128 灯シーンで参照シェーダと 0 px。ベンチ再測定は GPU 使用中（PathOfExileSteam.exe / blender.exe）で保留・性能合否未確認（参考: Sprint 35 時点 bench_1k p95 2.5228ms、bench_lights 1.8102→2.7317ms） |
| 36 | GPU スケルトンアニメーション・キャラクターカリング・上限 | **bench_anim_100 p95 5.967→1.511ms（点検修正後再測定 6.230→1.561ms、目標 6.9ms 以下を達成）**、p50 4.199→0.972ms（再測定 4.073→1.013ms）、draws 4,835→83。collector/bench_1k/bench_5k は同等（画像 0 px）、CPU 経路は変更前と同等（最大 1 px）、GPU 経路は骨パレット転置読みを `SkinBone` 構造体で修正（修正前 GPU vs CPU は `bench_anim_100` 6,872 px・最大差 196、修正後は全フレーム最大差 ≤94・差>30 は最大 4 px の孤立輪郭 1 px）。合わせてクロスフェード終了の補間スナップを `prevTime` 判定で修正（fade0.37 プローブ: 旧は frame53 でスナップ、新は frame53 で blend 0.9916 のまま補間し frame54 で終了。alpha=1 100 フレーム・セーブ再開 45/58/45 フレーム 0 px）、影 extent の外接球を `min(..., sliceFar)` + 手前/奥四隅の大きい半径に修正（fov50 16:9 で extent 5.73%/8.42%/3.70% 減、回転 60 フレームで 4 カスケードとも単一値） |

### 測定で分かった次の課題（数値の根拠つき）

1. **200 体を超えるキャラクター**: 100 体で `cpuPrepareMs` p50 0.183ms（姿勢評価＋パレット書き込み）、ディスパッチ記録 0.031ms、GPU total 0.830ms、CPU 全体 0.449ms。さらに増やすと (a) キャラクターごとの 1 ディスパッチ（100 dispatch/frame）と (b) CPU のクリップ評価（クリップ名検索・ベクトル確保を含む）が次に効いてくる。全キャラクターを 1 本のソース/パレット/出力バッファにまとめて 1 ディスパッチにする、クリップ名を番号化して評価器を再利用する、評価を複数スレッド化する、の順が候補。あわせて現在の境界球は階層の最大並進・回転の上限から求める保守的な球なので、実測 AABB に近づけると画面外カリング率が上がる。
2. **アニメーションの無い大規模シーン**: bench_5k の GPU total 2.788ms の内訳は opaque 1.113ms・shadow 0.933ms・depth 0.284ms・ao 0.260ms（三角形 4,312,201）。影と不透明描画の三角形数が支配的なので、LOD（遠景メッシュの簡略化）や影の更新間隔/解像度の最適化が次の候補。描画命令は 341 と十分少なく、CPU 記録（otherRecordMs 1.7〜1.8ms）も残っているため、複数スレッドでのコマンド記録も数値次第で有効。
3. **固定費（小シーン）**: collector の GPU total 0.748ms のうち ao 0.204ms・shadow 0.047ms・depth 0.013ms・resolve/bloom/tonemap/fxaa 合計 0.129ms。AO とポストチェーンが固定費の約半分を占めるため、ao の解像度/サンプル数削減や低負荷時のスキップ、ポストパスの統合が効く余地がある。
4. **未対応機能（指示書の候補）**: ブレンドツリー・IK・モーフターゲット・ルートモーション、TAA・SSR・自動露出、ローカルライトの影、glTF 半透明、BC 圧縮テクスチャ、非同期読み込み、超解像。Sprint 36 の 100 体計測では単一スレッド GPU 変形に十分余裕があるため、これらは「ゲーム制作に必要な機能」として優先度を人間が決めるのがよい。
5. **検証環境の制約**: Sprint 34〜35 のベンチは他プロセスが GPU を使用して保留になった。Sprint 36 は最初の計測時はゲーム等の GPU 使用プロセスが無い状態で 70 回計測できたが、今回の最終 exe 再測定（2026-12-27 05:30〜06:00）は `PathOfExileSteam.exe` / `blender.exe` が GPU を使用し（5 分おき最大 30 分待っても空かず、終了させない）、1080p 50% の 5 回中央値（frame p50/p95 0.7217/1.1962ms、gpu total p50/p95 0.5775/0.6175ms）以外は保留・性能合否未確認となった。将来の性能比較でも測定直前・直後の `nvidia-smi` 確認を継続する必要がある。Studio GUI の操作自動化と RTX 4060 Ti 以外の実機（特に WARP の性能）は引き続き未確認。
