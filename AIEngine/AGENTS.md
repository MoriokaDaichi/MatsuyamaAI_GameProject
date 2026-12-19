# AGENTS.md — AI 開発者向けの作業規約（AIEngine）

このリポジトリは **AI が実装・調整・テストプレイの主担当** を行い、**人間は GUI（AIEngine Studio）で最終調整と確認を行う** 前提で設計されている。
3 人のチームメンバーがそれぞれの AI（DeepSeek Flash など）で作業する。作業前にこのファイルと `llms.txt` を読むこと。

## プロジェクトの北極星
- **Windows ネイティブ（.exe） / C++20 / Direct3D 12**。外部依存は **vendoring 済みの Dear ImGui（`third_party/imgui/`、MIT）と cgltf（`third_party/cgltf/`、MIT）のみ**（cgltf は Sprint 1 で glTF/GLB 読み込み用にチーム承認済み）。新規の外部ライブラリ導入は必ず提案・合意してから（勝手に増やさない）。
- **テキストが正本（Source of Truth）**。シーン・設定・レポート・ログ・AI への依頼メモはすべて JSON。GUI は独自のバイナリ形式を持たず、同じ JSON を読み書きするビューに過ぎない。
- **AI の操作面は CLI / JSON / ファイル、人間の操作面は AIEngine Studio（`AIEngineStudio.exe`）**。互いの変更はライブリロードで反映し合う。
- **AI が自分で実装し、起動し、スクリーンショットを見て、自動プレイテストで合否を判定できる** 状態を常に保つ。
- ゲーム内容はまだ相談中。エンジン側は特定のゲームに依存しない汎用コンポーネントを保つ。

## 必ず守る不変条件
1. **決定論性**: `Game::step` に乱数・実時間・`rand()`・非決定的な入力を持ち込まない。同じシーン・同じ入力列なら必ず同じ `stateHash` になる。乱数が要る場合はシード付きの自前 LCG を `Bot` のように引数で渡す。
2. **ヘッドレス純度**: `game.*`, `bot.*`, `scene.*`, `json.*` は Windows/D3D12/ウィンドウ/ImGui API に依存させない。`sim` は GPU なしで動くこと。`bot.cpp` の `runHeadlessPlaytest()` も同様。
3. **ボットは人間と同じ入力経路**: ボットは `InputState` を返すだけ。`Game` の内部状態を直接書き換えない。Studio の「手動」操作も同じ `InputState` 経路。
4. **データはテキスト JSON**: シーン・レポート・ログ・`ai_notes.json` は JSON。読み込みエラーには「どのキーが」「何が悪いか」を必ず入れる。バイナリのシーンファイルやエディタ専用形式を作らない。保存は `saveScene()` を使い、スキーマ・キー順・6 桁有効数字の読みやすい形を保つ。
5. **表示とスクショの一致**: ランタイムの画面表示もスクショも Studio のビューポートも、すべて `SceneGpu` のオフスクリーン RT を通る。`watch --shots` の PNG と実際の画面が一致する状態を保つ。
6. **後方互換な CLI**: 既存フラグを壊さない。変更・追加したら README と `llms.txt` を同じコミットで更新する。
7. **Studio はテキストを汚さない**: インスペクター編集はメモリ上の `sceneDef` を変更 → 即 `game.load()` で反映 → 「保存」で `saveScene()`。外部（AI / 他メンバー）が JSON を書き換えたら、未保存の編集が無い限り自動再読込する。この仕組みを壊さない。

## ビルドと検証（変更したら必ず実行）
```bat
cd /d <リポジトリの場所>\AIEngine   :: 例: D:\Project\MatsuyamaAI_GameProject\AIEngine（各自の環境に合わせる）
tools\build.bat                     :: ビルド → build\bin\AIEngine.exe と AIEngineStudio.exe（shaders/ scenes/ も exe 隣へコピー）
tools\playtest.bat                  :: 自動テスト（greedy PASS / 決定論一致 / idle FAIL）
build\bin\AIEngine.exe sim --bot greedy --report reports\t.json --log reports\t.jsonl
build\bin\AIEngine.exe watch --bot greedy --shots shots\check --shot-every 90 --report reports\w.json
tools\studio.bat                    :: Studio を AIEngine/ から起動（build\bin\AIEngineStudio.exe --scene なし）
```
- 画面を見るときは `watch --shots` で出た PNG（`shots\check\final.png` など）を画像として読む。
- **Studio 自身の画面確認**: `AIEngineStudio.exe` は Win32 GUI サブシステム（コンソールなし）。AI が確認するときは PrintWindow（`PW_RENDERFULLCONTENT=2`）でウィンドウを PNG キャプチャして読む。`CopyFromScreen` は DPI 仮想化と前面ウィンドウの影響を受けるので非推奨。UI 映え（レイアウト崩れ・文字化け）は必ずスクショで確認する。
- `watch` と Studio は実際にウィンドウを開くので、ユーザーが PC を使っているときは `sim` を優先し、`watch` は短時間（`--frames` 指定）にする。
- シェーダ（`shaders/basic.hlsl`）は exe 隣のコピーが読まれる。ソースだけ直して再ビルドしない場合でも `build\bin\shaders\basic.hlsl` へコピーするか、再ビルドする。
- 終了コード: `sim`/`watch` は合格 0、不合格 1、引数エラー 2。

## ソース構成（Sprint 0 以降）
- `aie_core` 静的ライブラリ: `json`, `scene`, `game`, `bot`, `platform_win32`, `png`, `gltf_loader`, `scene_gpu`, `renderer`
- `imgui` 静的ライブラリ: `third_party/imgui/` の必要ファイルのみ（Win32 + DX12 バックエンド）。`/w` で警告抑止
- `AIEngine.exe`: `src/main.cpp` のみ（ランタイム CLI）
- `AIEngineStudio.exe`: `src/studio.cpp` のみ（GUI、`WIN32_EXECUTABLE` + `/ENTRY:mainCRTStartup`）

## 既知の技術メモ（D3D12 / Win32 / ImGui）
- **SceneGpu**（`scene_gpu.h/.cpp`）: シェーダ読込・ルートシグネチャ・PSO・4 メッシュ・オフスクリーン RT・深度を所有。`record(cmd, cam, rc, items)` は RT を `RENDER_TARGET` に遷移→描画→`PIXEL_SHADER_RESOURCE` で終える。ランタイム（`Renderer`）はその後 `COPY_SOURCE` に遷移してバックバッファ／読み戻しへコピー。Studio は SRV としてビューポートに描画。
- **ルートシグネチャ**: Sprint 1 で v2 に変更（param0 = Frame 定数 CBV、param1..3 = ルート定数 `b1`/`b2`/`b3`、param4..5 = SRV テーブル `t0`/`t1`）。詳細は下の「レンダリング v2（Sprint 1）」を参照。
- **HLSL**: `#pragma pack_matrix(row_major)` + `mul(float4(p,1), M)` の行ベクトル規約。C++ 側は DirectXMath の S*R*T をそのまま渡す。`sunDir` は「光源の方向」。HLSL の予約語に注意（`line` などは変数名にできない）。
- **場所に依存する名前**: MSVC の `/I src` があるため、`src/` に `math.h` や `windows.h` など標準ヘッダと同名のファイルを置かない。
- **Studio の D3D12 構成**（`studio.cpp` の `Dx12Host`）: デバイス・キュー・スワップチェーン（`R8G8B8A8_UNORM`、FLIP_DISCARD、2 バッファ）・RTV ヒープ・**shader-visible SRV ヒープ（64 個）** を所有。ImGui の DX12 バックエンドには `SrvDescriptorAllocFn/FreeFn` でこのヒープを貸し出す。`SceneGpu` のビューポート SRV は同じヒープから 1 個予約し、`ImTextureID` に `D3D12_GPU_DESCRIPTOR_HANDLE.ptr` を入れて `ImGui::Image(ImTextureRef(id), ...)` で表示する（ImGui 1.93 のテクスチャ API）。
- **Studio の 1 フレーム**: メッセージ処理 → ImGui NewFrame → UI 構築（`drawStudioUI`）→ シミュレーション 1 ステップ → ImGui::Render → 前フレームのフェンス待ち → コマンドリスト 1 本に「SceneGpu のシーンパス → バックバッファ RTV に ImGui 描画」を記録 → 実行 → Signal → Present(1, 0)。`Present` の第 2 引数は Flags（0 を渡す。待機時間ではない）。
- **Studio のレイアウト**: 固定分割（メニューバー → ツールバー → 左ヒエラルキー / 中央ビューポート / 右インスペクター → 下部タブ（コンテンツ / プレイテスト / コンソール / AIメモ）→ ステータスバー）。DPI スケールは `UI(v) = v * g_uiScale` を通す。ImGui のスタイルも `ScaleAllSizes(dpiScale)`。フォントは `style.FontSizeBase = 15 * dpiScale` ＋ system の日本語フォント（`YuGothM.ttc` → `meiryo.ttc` → … の順に試す）。ImGui 1.92+ は動的グリフなので glyph ranges 指定は不要。
- **Studio のデータフロー**: インスペクター変更 → `sceneDef` を書き換え → `applySceneEdit()`（`game.load(sceneDef)`、再生中ならボット再初期化）→ `dirty = true` → 「保存 (Ctrl+S)」または `ImGuiMod_Ctrl | ImGuiKey_S` で `saveScene()`。`sceneMtime` を 20 フレームごとに確認し、外部変更があって `dirty == false` なら `openSceneFile(..., keepView=true, ...)` でライブリロード。
- **JSON**: オブジェクトは挿入順を保持する `std::vector<std::pair<std::string, Json>>`（旧 `std::map` ではない）。数値は `%.9g`。`json.cpp` のパーサは UTF-8 BOM を許容する（PowerShell 等が付けるため）。
- **プレイテストハブ**: `runHeadlessPlaytest()` を呼び、`reports/studio_playtest.json` に保存する。`sim` と同じ計算・同じ `stateHash` になる。

- **レンダリング（Sprint 1〜）**: `basic.hlsl` はリニアライティング → フィルミックトーンマップ → ガンマの順。素材色・ambient・fog は sRGB としてリニア化し、ライト（ambient/sun）もリニア前提のため `kExposure = 1.0`。`emissive` は sRGB 風の表示色を `saturate` してリニア化 × `kEmissiveGain (1.15)`、床グリッドは床シェーダー内で加算。空パス `SkyVSMain/SkyPSMain` は深度無効のフルスクリーン三角形で、`gModel`（b1）に `inverse(view * proj)` を入れて本描画前に 1 回だけ `DrawInstanced(3)`。空の地平線色は `fogColor` から導出し、地平線でフォグ色と一致する。
- **Studio の PNG プレビュー**: `loadTextureCached()` が WIC で BGRA にデコード → アップロードバッファ経由で D3D12 テクスチャ化 → `dx.srvAlloc` から SRV を 1 個予約して `ImTextureID` として返す。GPU が空いている必要があるので、Studio のフレーム冒頭で `dx.waitIdle()` を呼んでから UI を構築する（この waitIdle を消さないこと）。コンテンツ再読込時は `freeAllTextures()` で SRV を返却する。キャッシュは 16 枚を超えると全解放。
- **Studio のウィンドウサイズ**: プライマリモニタの作業領域（`GetMonitorInfoW` の物理ピクセル）に収まるようクライアントサイズをクランプする。2018x1172 のウィンドウが 2560x1440（125% 表示）の画面に収まる前提でレイアウトを確認している。
- **レンダリング v2（Sprint 1）**: ルートシグネチャは param0=Frame 定数 CBV、param1..3=ルート定数 b1(16)/b2(4)/b3(4)、param4=SRV テーブル t0（マテリアルテクスチャ）、param5=SRV テーブル t1（シャドウマップ）、静的サンプラ s0（リニアラップ）/s1（比較・未使用でも宣言あり）。gEmissive.w（b3.w）はフラグ（bit0=グリッド床）。SceneGpu::init(device, queue, w, h, shaderPath, srvCpu)。SRV ヒープは 256 個で、index0=シャドウマップ（R32_TYPELESS を DSV D32_FLOAT / SRV R32_FLOAT、2048²）、index1=白 1x1 テクスチャ、index2..=キャッシュしたテクスチャ/モデル埋め込みテクスチャ。シャドウは深度専用パス（ShadowVSMain、法線方向に少し押し出し、PS 無し）→ メインで 3x3 PCF（SampleLevel(gSampler) による手動比較）。ライトは sunDir から XMMatrixLookAtRH＋XMMatrixOrthographicRH(±26, 1..140)。**床メッシュの法線は +Y を明示すること**（以前 pushTri の巻き順で -Y になり、床に太陽光と影が乗らないバグがあった）。
- **テクスチャ / モデル**: シーン entity に任意で "texture": "assets/..." と "model": "assets/....glb" を追加（EntityDef::texture/model → DrawItem）。同時指定時は model が優先。パスは cwd → exe ディレクトリの順に解決（assets はビルド時に exe 隣へコピー）。ensureTexture() はパス+mtime でキャッシュし、WIC で BGRA デコード→アップロード用コマンドリストで同期アップロード。ensureModel() は loadGltfModel()（cgltf。静的三角形、POSITION/NORMAL/TEXCOORD_0、baseColorFactor/Texture、ノード階層をワールド行列に展開。スキニング/モーフは未適用）で読み込み、プリミティブごとに VB/IB を作成。**cgltf のノード行列は column-major の列ベクトル規約だが、16 float をそのままコピーすれば DirectXMath の row-major 行ベクトル行列として正しい**（転置すると平行移動が w 列に入り投影が壊れる）。モデル描画は inst.matrix * entityMatrix。失敗時はマゼンタのキューブでフォールバックし、takeAssetMessages() に警告を溜める（Studio は毎フレーム先頭で拾ってコンソールへ）。
- **シーン更新時のアセット再読込**: Studio で texture/model パスを編集すると applySceneEdit → game.load で次フレームの record() が新パスを ensureTexture/ensureModel で読み込む。テクスチャは mtime 変更で再アップロード、モデルは新エントリを追加して modelIndex_ を差し替え（旧リソースは解放せず保持）。
## 実装の流れ（推奨）
1. 変更内容をコンポーネント/データ/CLI/Studio のどこに置くか決める（ゲーム固有のルールは `game.cpp` と `scenes/*.json` に閉じ込める）。
2. 実装 → `tools\build.bat` → `sim` で合格と `stateHash` 確認 → `watch --shots` または Studio の PrintWindow キャプチャで画像確認。
3. テストを追加/更新（新しいボット、`playtest.bat`、レポートのチェック項目、Studio の表示確認など）。
4. README / `llms.txt` / AGENTS.md のうち関係するものを更新。
5. コミットメッセージは「何を」「なぜ」を 1 行で。

## 現在の状態と今後の候補（Sprint 4 まで完了）
- 完了: Phase 0（D3D12 描画・決定論的 sim・ボット自動テスト・レポート・スクショ読み戻し）、Sprint 0（コアライブラリ化・`SceneGpu` 分離・AIEngine Studio・シーン書き出し・ライブリロード・AIメモ・ヘッドレス実行ヘルパ）、Sprint 1 コア（シャドウマップ・PNG テクスチャ・glTF/GLB 静的モデル・空・トーンマップ・PNG プレビュー）、Sprint 2 コア（Jolt 物理・各種コライダー・キャラクターコントローラ・接触/トリガーイベント・カメラリグ4種・XInput ゲームパッド・入力スクリプト録画/再生・Studio コライダー可視化/リプレイタブ）、Sprint 3 コア（HUD 2D パス＋GDI 日本語アトラス＋JSON hud、XAudio2 WAV 音声・BGM フェード・3D 距離減衰・`soundEvents`、settings.json・音量/言語/キー割当、`saves/slot1.json` セーブ/復元、ja/en ローカライズ、タイトル/ポーズ/クリアフロー、60Hz 実時間ペーシング、Studio 設定タブ）、Sprint 4 コア（`validate`・`image-diff`・`mcp` サーバー・デバッグオーバーレイ・GIF 録画・クラッシュレポート・Steamworks 動的ロード差し込み口・CI workflow・`tools\package.bat`・Studio シェーダーホットリロード/デバッグ情報/レビュータブ）
- 今後の候補: インタラクティブ UI キット（ボタン/メニュー・UI イベント）、OGG 音源・音の左右パンニング、汎用状態機械・タイマー・スポーン・シーン遷移、カプセル/メッシュ/複合コライダー、Studio ギズモ、MP4 等の動画録画（現状は GIF）、PR 承認待ちキューの直接連携、Steamworks 実 SDK 組み込み、スキニング/PBR/ポストプロセス、可変解像度/インスタンシング、実ゲームコンテンツ

## Sprint 2 メモ（Jolt Physics）
- `third_party/JoltPhysics/` に Jolt 5.7.0（MIT）を vendoring（Jolt/ と Build/ のみ）。CMake で `add_subdirectory(... EXCLUDE_FROM_ALL)` し、Jolt 静的ライブラリを `aie_core` にリンク。Jolt ターゲットのコンパイル定義（JPH_DEBUG_RENDERER 等）はディレクトリ伝播するので、Jolt ヘッダを include する側も必ず同じ定義でコンパイルされる（CMake 経由でビルドすること）。
- **Jolt 初期化順**: `JPH::RegisterDefaultAllocator()` → `JPH::Factory::sInstance = new JPH::Factory()` → `JPH::RegisterTypes()`（`src/physics.cpp` の static ラムダで 1 回だけ）。これを飛ばすと `RegisterTypes()` でクラッシュする。
- `PhysicsWorld`（`src/physics.h/.cpp`）: シングルスレッド JobSystem（`JobSystemSingleThreaded`）で決定論を維持。ObjectLayer は 0=NON_MOVING（床・壁）、1=MOVING（動的剛体）。`init(arenaHalf, worldGravityY)` が床（上位面 y=0）と不可視の境界壁（中心 ±(arenaHalf+0.5)）を作る。`addStaticBox/addDynamicSphere/addDynamicBox/addCharacter/characterStep/raycast` を提供。
- `Game` は `PhysicsWorld physics_`（move-only）・`playerCharacter_`・`entityBody_` を所有。`Game::reset()` で物理世界を作り直す。`Game` はコピー不可・ムーブ可（`main.cpp` の runWatch/runSim は `SceneDef` から `Game` を作り直す）。プレイヤーは CharacterVirtual（球半径 playerRadius、静的レイヤのみと衝突＝動く球は透過）。動く球は Jolt 動的球（restitution/friction/velocity）で、`step` ごとに位置・速度を読み戻す。
- プレイヤーの入力速度計算（加減速）は維持し、`characterSetLinearVelocity` → `characterStep` → 位置読み戻し（アリーナ境界で安全クランプ）→ `physics_.step(dt)`。平地では旧実装と同じ軌跡になり、`stateHash f3dd4c07d56f5920` を維持している。
- **コライダー / イベント**: `solid` は `scale*0.5` の静的箱（userData = エンティティ番号、world は `kWorldUserData`）。`trigger` は球トリガーで `Game::triggerEvents` に enter/exit を記録。Jolt の `ContactCollector` が接触 begin/end を集め、`Game::contactEvents` に entityA/B（world 含む）と phase を記録（毎ステップ `takeContactEvents()` で drain）。レポート JSON の `triggerEvents` / `contactEvents` に出力。`ContactCollector` はシングルスレッド JobSystem 前提でロックなしに push しているので、マルチスレッド化するなら要ロック。
- **カメラリグ**: `CameraCfg.mode` = `follow`（既定・旧来の固定追従）/ `thirdPerson`（yawDeg・pitchDeg・distance・`wallAvoid` の Jolt 静的レイキャストで壁の手前へ）/ `firstPerson`（`eyeHeight`・自機メッシュ非表示）/ `orbit`（`distance`=半径・`height`・`orbitSpeedDeg`）。`thirdPerson`/`firstPerson` は `InputState::lookX/lookY` で yaw/pitch を更新し、移動入力をカメラ基準へ回転（yaw=0 では世界軸と同一）。収集で 0.25 秒の決定論的シェイク。既定 `follow` とボット入力（look=0）では `stateHash` 不変。
- **入力 / リプレイ**: `src/input.h/.cpp` の `InputScript`（`{"version":1,"scene":"...","frameCount":N,"frames":[[x,z,jump(0|1),lookX,lookY],...]}`）を `saveInputScript` / `loadInputScript` で JSON 保存・読込。`Json::dump` は `%.9g` なので float が完全往復し、`--record-input` → `--input` で `stateHash` がビット一致する。`pollGamepad()` は XInput を `LoadLibraryW` で動的ロード（xinput.lib 不要）、`mergeGamepad()` でキーボード入力に合成。CLI `play` は Q/E カメラ回転＋ゲームパッド対応。
- **Studio**: 下パネル「リプレイ」タブ（`drawReplayTab`）で録画→`replays/studio_replay.json`（git 対象外）保存→読込→「再生にリプレイ入力を使う」→再生、スライダー/前後ボタンは `applyReplayToFrame()` でフレーム 0 から再計算して一時停止（`playMode=2`）。`stepSimulation(st, manualAllowed, recordFrame)` はリプレイ時 `replayFrames[replayFrame]` を適用し、再生中は録画フレームを `recordFrames` に追記。`showColliders` で `drawColliderOverlay()` が RH LookAt/Perspective でワイヤーフレーム（黄=固体箱・水=動的球・紫=トリガー・緑=プレイヤー）をビューポートに重ねる。インスペクターでカメラリグ・`solid`・`trigger` を編集可能。`applyReplayToFrame` は必ず `playMode=2` にする点に注意。

## Sprint 3 メモ（HUD・音・設定/セーブ・ローカライズ・フロー）
- **HUD**: `src/hud.h`（`HudWidgetDef` / `HudCfg` / `HudContext` / `HudFrameInput`）、`src/font_atlas.*`（GDI で 1024² RGBA アトラスをオンデマンド生成。左上 4×4 は白テクセル予約）、`src/hud_gpu.*`（`HudVSMain`/`HudPSMain` を `shaders/basic.hlsl` の末尾からコンパイル。**シェーダレジスタは b4 / t2 / s2** を使う — 既存の b0..b3 / t0,t1 と衝突させない。`HudGpu::init` の RootSignature も同じ番号）。`SceneGpu::record(cmd, cam, rc, items, const HudFrameInput* hud)` が 3D の後（オフスクショット前）に `HudGpu::draw` を呼ぶ。`SceneGpu` は `HudGpu`/`FontAtlas` を `unique_ptr` で所有し、`SceneGpu()` コンストラクタは cpp 側定義（不完全型のため header で `= default` にしない）。HUD テクスチャアップロードは `HudGpu::uploadAtlas()` が専用の upload コマンドで同期実行（初回作成時は COPY_DEST なので PSR→COPY_DEST バリアを飛ばす）。シーン JSON の `"hud": {"widgets":[...]}` は `scene.cpp` で検証・保存。Studio は `st.showHud` で `HudFrameInput` を渡し、HUD 表示中は Studio 自前のカメラバッジ/凡例/ヒントを隠してクリーンなプレビューにする。
- **音**: `src/audio.h/.cpp`（XAudio2 を CMake の `xaudio2` でリンク。WAV は 16bit PCM のみ対応・立体/モノラル。`AudioEngine::setConfig` / `setVolumes` / `startBgm` / `stopBgm` / `playEvent` / `update(dt)`。`update` でフェード ramp と終了ボイスの Reap を行うので毎フレーム呼ぶこと）。`AudioCfg`（`master`・`bgm`・`sfx` 配列）は `scene.h` の `SceneDef::audio`、`scene.cpp` で `"audio"` を parse/save。`Game::step` は `soundEvents` に `SoundEvent{"jump"|"collect"|"clear"|"trigger", pos, volume}` を push（reset で clear）。`bot.cpp` のレポート JSON に `soundEvents` を出力。ランタイム/Studio は `soundCursor` で未再生イベントだけを `audio.playEvent(ev, game.camera.eye)` に渡す。`applyReplayToFrame` は `soundCursor = game.soundEvents.size()` にしてスクラブ時に全イベントが鳴らないようにする。サンプル WAV は `assets/sounds/`（生成は手続き合成）。
- **設定 / セーブ**: `src/settings.*`（`Settings`、`loadSettings("settings.json")` は cwd → exe 隣 → 既定値、`saveSettings`。キー名は `"W"` `"Space"` `"F5"` 等で `keyNameToVk`/`vkToKeyName`、Studio は `imguiKeyFromVk` で ImGuiKey に変換）。`src/savegame.*`（`writeSaveFile` / `readSaveFile`、`Game::saveStateJson` / `loadStateJson` はプレイヤー位置速度・カメラ・取得済み結晶 ID・進入中トリガー・動く球の位置速度・フレーム/時刻/クリア状態を保存。`reset()` 後に `physics_.characterSetPosition` と `physics_.bodySetPosition` で復元）。CLI: `--lang <ja|en>`（play/watch/sim）、`--load-save <file>`（play/watch/sim）、`--save-state <file>`（watch/sim）。手動プレイは F5/F9 で `saves/slot1.json`、P でポーズ、`flow.titleScreen` でタイトル画面。Studio「設定」タブ（`drawSettingsTab`）は音量・言語・キー割当（即時保存）とスロット 1 セーブ/ロード。`settings.json`・`saves/`・`replays/` は `.gitignore` 済み。
- **ローカライズ / フロー**: `src/localization.*`（`locales/<lang>.json` をフラットな key→string として読む。`tr(key, fallback)`）。HUD の `textKey` は widget の `text` をフォールバックに使う。`SceneDef::titleScreen`（`"flow": {"titleScreen": true}`）は手動プレイのみタイトル表示（watch/sim/Studio は即プレイ）。`HudContext::paused/title` は `main.cpp` の play ループがセットし、`visible: "paused"|"title"|"playing"` の判定に使う。
- **実時間ペーシング**: `main.cpp` の `paceFrame()` を play と watch のループ末尾で呼ぶ（60Hz）。Studio は main ループで `lastSimTime` / `simAccumulator` を使い、playMode==1 のときだけ 1/60 秒ごとに最大 4 ステップ進める。`sim` は最速のまま。ペーシングを外すと環境によって 9 倍速になるので注意。
- 未対応（Sprint 4 以降）: ボタン等インタラクティブ UI、OGG、音の左右パンニング、汎用状態機械・タイマー・スポーン・シーン遷移、カプセル/メッシュ/複合コライダー、Studio ギズモ。

## Sprint 4 メモ（検証・差分・GIF・MCP・クラッシュ・CI/配布・Studio 仕上げ）
- **CLI 追加コマンド**: `AIEngine.exe validate [--scene <file>] [--strict] [--report <file>]`（`src/validate.*`。`validate` は `--scene` をカレント相対で優先解決し、ソースの `scenes/*.json` を検証する。ルートはシーンの親が `scenes` ならその親、それ以外は cwd）。`AIEngine.exe image-diff <a.png> <b.png> [--threshold <mean>] [--report <file>] [--diff <out.png>]`（`src/image_diff.*` ＋ `png.cpp` の `readPngBgra`）。`AIEngine.exe mcp`。`--crash-test` は意図的にアクセス違反を起こしてクラッシュレポートを確認する開発者向けフラグ（`--help` には載せていない）。`validate` の既定シーンは `resolveAsset` ではなく cwd 優先（ビルド時に build/bin/scenes へコピーされた古い scene を検証しないため）。
- **デバッグオーバーレイ**: `HudFrameInput::debugLines`（`const std::vector<std::string>*`）を追加。`hud_gpu.cpp` の `buildHudVertices` は `cfg` が nullptr でも debugLines があれば描画する（左上 y=104 基準のパネル、14px テキスト）。`SceneGpu::record` の描画条件も `hudHasWidgets = cfg widgets || debugLines` に変更済み。ランタイムは play/watch で F3 トグル・`--overlay` 初期 ON、Studio は `showDebugOverlay`（リプレイタブの「デバッグ情報 (FPS/座標)」）と `appendStudioDebugLines`。
- **GIF 録画**: `src/gif.*` の `GifRecorder`（RGB332 固定パレット、GIF89a + NETSCAPE2.0 無限ループ、LZW は最小コードサイズ 8・辞書 4096 で `nextCode > (1 << codeSize)` でビット幅を増やす実装。System.Drawing で 44 フレーム GIF のデコード確認済み）。`Renderer::render(..., const wchar_t* shotPath, const HudFrameInput* hud, std::vector<uint8_t>* grabDownscaled = nullptr, int grabW = 320, int grabH = 180)` が readback バッファを共有して `downscaleBgra` でダウンスケールする。`watch` / `play` の `--gif <file> --gif-fps <n>`（1..60、60/fps フレームごと＋最終フレーム、最大 900 フレーム・メモリ上限）。`finish()` は 0 フレームならファイルを消して false。
- **クラッシュレポート**: `src/crashlog.*`。`installCrashHandler("AIEngine")` を `main.cpp` の `main` 冒頭、`installCrashHandler("AIEngineStudio")` を `studio.cpp` の `main` 冒頭で呼ぶ。`SetUnhandledExceptionFilter` が `reports/crash_<app>_<YYYYMMDD_HHMMSS>.txt` に例外コード・例外アドレス（モジュール+オフセット）・アクセス違反の read/write とアドレス・レジスタ・`CaptureStackBackTrace` のモジュール+オフセット列を書く（書き込めなければ exe 隣の reports にフォールバック）。リリースビルドには PDB が無いので関数名は未解決（offset のみ）。`triggerTestCrash()` で検証可能。
- **Steamworks 差し込み口**: `src/steam_bridge.*`。`LoadLibraryW(L"steam_api64.dll")` → `GetProcAddress`（SteamAPI_Init / Shutdown / RunCallbacks / SteamUserStats / ISteamUserStats_SetAchievement / StoreStats / GetAchievement）→ `SteamAPI_Init()`。失敗時は `status()` に理由を入れて false（DLL 無しでも通常動作）。`main.cpp` の play/watch は起動時に `SteamBridge steam; steam.init()` し、`game.collected > 0` で `ACH_FIRST_ORB`、`game.cleared` で `ACH_COLLECTOR_CLEAR` を解除、毎フレーム `runCallbacks()`。`steam_api64.dll` を exe の隣に置けば動的ロードされる（実 SDK のヘッダ・import lib は未導入）。
- **MCP サーバー**: `src/mcp_server.h/.cpp` の `runMcpServer()`。stdin/stdout を `_setmode(_O_BINARY)` して改行区切り JSON-RPC 2.0 を読み書きする。**stdout にはプロトコル応答以外を絶対に出さない**（デバッグ出力は stderr へ）。`initialize` はクライアントの protocolVersion をそのまま返す。ツール: `validate_scene`（loadScene+validateScene の JSON）、`run_playtest`（`runHeadlessPlaytest`、不合格時 isError）、`capture_screenshot`（自 exe を `watch --scene <絶対パス> ...` で `CREATE_NO_WINDOW` spawn、stdout/stderr は NUL、shotsDir 既定 cwd/shots、`report.json` を読んで screenshots と report を返す）、`image_diff`、`read_scene`。シーン引数は cwd 優先で解決し絶対パスに変換してから使う（build/bin の古いコピーを読まない）。
- **Studio**: `SceneGpu` のシェーダーホットリロード（20 フレームごとに `studioResolve("shaders/basic.hlsl")` の mtime を確認し、変わっていれば `sceneGpu.init(dx.device, dx.queue, 1280, 720, shaderWatchPath, &vpSrvCpu)` を再実行。HUD/フォント/テクスチャ/モデルは再初期化で作り直される。ログ「シェーダを再読み込みしました」）。`drawReviewTab` は `runCommandCapture`（`CreateProcessW` + パイプ + `CREATE_NO_WINDOW`、`cmd /c "chcp 65001>nul & git -C ... status --short --branch & echo. & git -C ... diff --stat & echo. & git -C ... log --oneline -8"`）の結果を表示。タブ順は コンテンツ / プレイテスト / リプレイ / 設定 / レビュー / コンソール / AIメモ。
- **CI / パッケージ**: ルート `.github/workflows/ci.yml`（windows-latest、`AIEngine` を working-directory に `tools\build.bat` → `validate --strict` → `tools\playtest.bat` → `sim --record-input` → `sim --input`、`AIEngine/reports/` を artifact 化）。`tools\package.bat` は `build.bat` を呼んでから `tools\package.ps1` を実行し、`dist\AIEngine-<ver>-win64(.zip)` を作る（`dist/` は `AIEngine/.gitignore` 済み）。`--gif`・`--overlay`・`--gif-fps` は play/watch 共通オプション。
- **ドキュメント規約（PR #4 以降）**: スクリプトやドキュメントに特定 PC の絶対パス（`C:\Users\...` 等）を書かない。`tools\build.bat` は vswhere で vcvars64 を自動検出し、見つからなければ PATH の cmake/ninja にフォールバックする。Jolt の `third_party/JoltPhysics/Build/` は `.gitignore` の `!third_party/JoltPhysics/Build/` で追跡対象（クリーンクローン必須）。
