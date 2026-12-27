# AIEngine — AI が開発・テストプレイする前提の国産 3D ゲームエンジン

**Windows ネイティブ（.exe） / C++20 / Direct3D 12 / テキストが正本 / AI ファースト + 人間用 GUI「AIEngine Studio」**

- 3 人チーム + 各自の AI（DeepSeek Flash など）でゲームを開発・公開することを想定
- **正本（Source of Truth）はテキスト**：シーン・設定・ログ・レポート・AI への依頼メモはすべて JSON。AI の操作面は CLI、人間の操作面は GUI
- **AIEngine Studio**：UE / Unity のエディタ構成を参考にしたネイティブ GUI。同じシーン JSON を読み書きし、AI が JSON を編集すると自動で再読込（ライブリロード）、GUI の編集はそのまま JSON に保存される
- 同じシミュレーションコードを「手動プレイ」「可視オートプレイ」「ヘッドレス自動テスト」「Studio 内再生」で共有

![AIEngine Studio](docs/studio.png)

> 現在のデモシーンは「Collector Playground」— シアンの自機を動かして金色の結晶 9 個を全部集める 3D プロトタイプ。

---

## 今できること

| 機能 | 内容 |
|---|---|
| **ネイティブ 3D 描画** | Win32 ウィンドウ + Direct3D 12（追加の描画ライブラリなし）。透視カメラ、深度バッファ、メッシュ描画、グリッド床、フォグ。**カスケードシャドウマップ（1〜4 枚の Texture2DArray・テクセル単位スナップ・比較サンプラの 3×3 PCF・カスケード境目のブレンド・カスケードごとのライト側カリング）**、**PNG テクスチャ**、**法線マップ＋ORM（AO/ラフネス/メタリック）テクスチャ**、**glTF/GLB 静的モデル**（複数プリミティブ・ノード変換・baseColor 係数/テクスチャ・metallic/roughness 係数）、グラデーション空（星・太陽グロー）、**PBR ライティング（Cook-Torrance GGX・メタリック/ラフネス・手続き IBL）**、**ローカルライト最大 256 灯（point / spot・StructuredBuffer + 32×18 画面タイルカリング、128 灯の負荷シーン対応）**、**HDR 描画（`R16G16B16A16_FLOAT`・リニア）＋段階的ブルーム＋露出/トーンマップ/グレーディング＋FXAA＋4x MSAA**、**ミップマップ（ベースはリニア空間縮小・法線は縮小後正規化・ORM は平均）＋異方性フィルタ（既定 8x、`render.anisotropy` で 1..16）**、**法線の逆転置行列変換（非一様スケール対応・倍率 0 でも NaN なし）**、リニアライティング、フィルミックトーンマップ＋ガンマ補正 |
| **メッシュ** | `sphere` / `cube` / `plane` / `diamond` を手続き生成（テクスチャ UV 付き）＋ glTF/GLB 静的モデル |
| **シーン** | `scenes/collector.json`（テキスト JSON）。カメラリグ、プレイヤー、ライティング、HUD、サウンド、ゲームフロー、エンティティ、コンポーネントを定義 |
| **物理（Jolt Physics 5.7.0）** | 60Hz 固定ステップ・決定論的（シングルスレッド JobSystem）。プレイヤーは `CharacterVirtual`（球・不可視のアリーナ境界壁）、動く球は動的剛体、床・壁・`solid` エンティティ（立方体→静的箱コライダー）は静的ボックス。`PhysicsWorld::raycast()`（静的のみ指定可）、Jolt `ContactListener` による接触 begin/end イベント、球トリガー（`trigger`）の enter/exit イベント |
| **カメラリグ** | `camera.mode`: `follow`（固定追従・既定）/ `thirdPerson`（yaw/pitch・Jolt レイキャストによる壁補正 `wallAvoid`）/ `firstPerson`（自機メッシュ非表示）/ `orbit`（周回）。`lookX/lookY` 入力（Q/E・右スティック）で回転、収集時に決定論的シェイク |
| **HUD / 2D UI キット** | シーン JSON の `"hud": { "widgets": [...] }` で `text` / `rect` / `bar` / **`button`** を定義。D3D12 の専用 2D パス（`HudVSMain` / `HudPSMain`）＋ GDI でラスタライズする日本語グリフアトラスで描画。テンプレート `{collected}` `{remaining}` `{total}` `{time}` `{frame}`、表示条件 `always` / `playing` / `cleared` / `notCleared` / `paused` / `title`、`textKey` で `locales/<lang>.json` を参照。**button はマウスホバー・押下表示・クリックで `action`（start / pause / resume / restart / quit / save / load）を実行**（手動プレイ時）。`watch` スクショ・手動プレイ・Studio ビューポートで同じ描画 |
| **サウンド（XAudio2）** | Windows 標準 XAudio2 で WAV（16bit PCM）を再生。シーン `"audio"` で BGM（ループ・フェード/クロスフェード）と効果音（`collect` / `jump` / `clear` / `trigger`、カメラ基準の 3D 距離減衰＋**モノラル音源の左右定位**）を定義。`Game::step` は決定論的な `soundEvents` を出力し、`sim` レポートに記録（音はシミュレーション状態に影響しない）。デバイスなしでも無音で動作 |
| **設定 / キーコンフィグ / セーブ** | `settings.json`（音量・言語・キー割当）、`saves/slot1.json`（プレイヤー位置・取得済み結晶・トリガー・動く球・**フローイベントの発火状態/アクティブ状態/移動済みエンティティ**を JSON で保存/復元。手動プレイは F5/F9、CLI は `--load-save` / `--save-state`、Studio「設定」タブからも操作） |
| **フローイベント（Sprint 6）** | シーン JSON の `"flow": { "events": [...] }` で、**タイマー**（`time:<秒>` / `frame:<n>`）・**収集数**（`collected:<n>`）・**トリガー**（`trigger:<id>:enter|exit`）・**クリア**（`cleared`）を条件に、**`activate` / `deactivate` / `spawn`**（非アクティブエンティティの出現、`at:[x,y,z]` で位置指定可）を実行。エンティティは `"active": false` で初期非表示にできる。決定論的で `sim` / `watch` でも動作、`sim` レポートで検証可能 |
| **PBR マテリアル＋複数ライト（Sprint 7/8）** | エンティティに `"metallic"`・`"roughness"`（0..1、既定 0 / 0.5）と、任意の **`"normalTexture"`**（接空間法線マップ PNG）・**`"ormTexture"`**（R=AO / G=roughness / B=metallic の PNG）を追加。新規 `"texture"` と同様に PNG 実体を `validate` が検査。シェーダは Cook-Torrance GGX＋Schlick Fresnel＋Smith 幾何項で太陽光とローカルライトを評価し、半球アンビエント＋簡易環境反射（IBL）を加算。法線マップはUV微分から接空間を生成して適用、ORM はメタリック/ラフネスを上書きし AO を間接光に乗算。`render.lights` に最大 256 灯の `point` / `spot` ライト（`pos`・`color`・`intensity`・`range`、spot は `dir`・`innerConeDeg`・`outerConeDeg`）。Sprint 35 で StructuredBuffer と 32×18 画面タイルのライトカリングに移行（1 タイル 128 灯超はフレーム全体を全ライト総当たりへフォールバック）。glTF の `metallicFactor` / `roughnessFactor` も読み込み |
| **ポストプロセス（Sprint 26 HDR）** | 3D シーンを HDR ターゲット `sceneColor_`（`R16G16B16A16_FLOAT`、4x MSAA 対応・非対応は 1x）にリニア放射輝度で描画し、**HDR のまま段階的ブルーム**（ソフトニー付き輝度しきい値 → 半分〜1/64 解像度の 13 タップ縮小 → 3×3 テント加重の加算拡大）→ **露出・ACES 風トーンマップ・ガンマ・彩度・コントラスト**（`ldrTarget_`。8bit への変換はここだけ）→ **FXAA**（`offscreen_`）→ HUD の順で適用します。`render.fxaa`（既定 true）・`render.bloom`（0..3、既定 0.25、0 で無効）・`render.bloomThreshold`（0..1.5、既定 0.85、露出前のリニア HDR 輝度のしきい値）・`render.exposure`/`saturation`/`contrast` で調整可能。エンティティに任意の `emissiveIntensity`（0..20、既定 1）を追加し、1 より大きい発光を HDR ブルームへ還元します。`validate` が範囲を検査します |
| **解像度・画質設定（Sprint 27）** | ウィンドウは 720p〜4K でリサイズ可能（`--width/--height`、既定 1280×720）、**F11 / `--fullscreen` で枠なしフルスクリーン切替**、`settings.json` の**画質プリセット**（`low` / `medium` / `high`(既定) / `ultra`）と**3D 内部解像度**（50〜100%、HUD は常に画面解像度）。リサイズ時は GPU 完了を待って解像度依存リソースだけを再作成し、影マップ・テクスチャ・モデル・シェーダは保持。最小化（0×0）中は描画をスキップし復帰後に再開。マウス HUD 当たり判定は解像度・内部解像度変更後も一致します。プリセット表とリソース一覧は「解像度と画質設定（Sprint 27）」を参照 |
| **環境光と遮蔽（Sprint 29）** | **深度プリパス（MSAA とは別の 1 サンプル深度）＋ハーフ解像度 SSAO** と、**HDR 環境マップ IBL（拡散照射・GGX スペキュラ・BRDF LUT）**。遮蔽は**環境光・IBL のみ**に掛かり、直接光（太陽・ローカルライト）と発光には掛かりません。半透明メッシュは AO 対象外です。環境マップは素材を追加せず、シーンの空の色（`fogColor`/`ambient`）・太陽の向き（`sunDir`）・太陽の色（`sunColor`/`sunIntensity`）からプログラムで生成し、空の設定が変わったときだけ作り直します。シーン JSON に `render.ao`（0..1、既定 0.6）・`render.aoRadius`（0.05..4、既定 0.8）・`render.environmentMap`（bool、既定 false）・`render.environmentIntensity`（0..4、既定 1）を追加。環境マップを指定しないシーンは従来の手続き IBL のままです。画質プリセット `low` では AO と環境マップを無効化します |
| **多数のライト（Sprint 35）** | `render.lights` を最大 **256 灯**（`kMaxSceneLights`）に拡張。ライトは Frame 定数 CB の固定配列を廃止し、**`StructuredBuffer`（`t13`）** に格納。画面を **32×18 の 2D タイル**（内部解像度に正規化、解像度・リサイズに追随）に区切り、CPU がタイル錐台とライト球の保守的判定でタイルごとのライトインデックスリスト（`t14` タイル情報、`t15` インデックス）を作成し、`PSMain` は自タイルのリストだけを評価します。タイル上限は **128 灯**（`kMaxLightsPerTile`）。上限を超えたフレームは全ライト総当たり（最大 256 灯、`gLightParams.w=0`）へフォールバックし、画面の区切り模様・取りこぼし・クラッシュを出しません。`validate` は 256 灯超を error、Studio の追加上限・表示も 256 灯。`bench_lights.json`（128 灯）を追加 |
| **スキンメッシュアニメーション（Sprint 32）** | スキン付き glTF/GLB（`JOINTS_0` / `WEIGHTS_0`・`skins`・ノード階層）を CPU スキニングして描画。エンティティに `"anim": { "clip": "Walk", "loop": true, "speed": 1.0, "start": 0.0 }` を指定すると、シミュレーション時刻から決まるクリップ位置（`start + time * speed`）で LINEAR / STEP クリップを再生（既定 loop true・speed 1・start 0）。`"anim"` が無いスキン付きモデルはバインドポーズ表示。静的モデルの描画経路・シェーダ・ルートシグネチャは不変。`validate` がクリップ名・値域を検査し、Studio インスペクターの「アニメーション (anim)」で編集可能 |
| **アニメーション切替・クロスフェード（Sprint 33）** | フローイベントに `action: "anim"`（`clip` 必須）を追加し、実行時にエンティティの再生クリップを切り替え可能に。エンティティの `anim.fade`（0..10 秒、既定 0 = 即時切替）を指定すると、切替時に直前クリップの姿勢から新クリップの姿勢へノードのローカル TRS（移動・スケールは線形、回転は slerp）をブレンドして滑らかに移行。新クリップは切替時刻から `anim.start` の位置で再生開始。ランタイムの上書き状態（クリップ・切替時刻・フェード中状態）は `animOverrides` としてセーブ／復元され、フェード途中の再開も決定論的に一致。`validate` が存在しない clip（利用可能一覧付き）・`clip` 欠落・`anim`／モデル無しターゲットを検出。Studio インスペクターに fade 欄を追加 |
| **GPU スケルトンアニメーション（Sprint 36）** | スキン付きキャラクターを **GPU のコンピュートシェーダ（`SkinCS`）** で 1 体 1 フレーム 1 回だけ変形し、その結果（`t18` の `StructuredBuffer`）を全影カスケード・深度プリパス・通常描画で共有します。骨の行列はフレームスロット別バッファへ毎フレーム書き込みます。**カメラにも全影カスケードにも入らないキャラクターは姿勢評価・変形・描画をスキップ**（カスケードごとに判定、`--no-cull` で OFF 比較可）。境界球は全クリップのキーとバインド姿勢から求めた保守的な上限（任意の回転・フェードのブレンド・スキン付きモデルに固定で付けた非スキンパーツを含む）です。上限は **1 フレームスロットあたり 524,288 頂点・8,192 骨**で、超えたキャラクターは明確なメッセージを出してスキップしクラッシュしません。CPU 変形の経路は `--cpu-skin` で比較用に残しています（画像は GPU とほぼ一致） |
| **半透明メッシュ（Sprint 17）** | エンティティに `"opacity": 0..1`（既定 1）を追加。1 未満の手続きメッシュは不透明描画の後に **奥から手前へソート**して `transparentPso_`（α ブレンド `SRC_ALPHA / INV_SRC_ALPHA`、深度テストあり・深度書き込みなし、MSAA 対応）で描画。影は落としません。`validate` が範囲を検査し、glTF/GLB モデルでは opacity 無視を警告。Studio インスペクターに不透明度スライダーを追加 |
| **決定論的パーティクル（Sprint 11）** | エンティティに `"emitter": { "rate": 10, "life": 2.2, "speed": 0.55, "size": 0.11, "rise": 0.35, "radius": 0.25 }` を付けると、アクティブな間だけ `color` / `emissive` を継承した加算合成ビルボードの光の粒（Sprint 16 で平面ビルボード＋ソフトグロー化）を周囲に放出します。`Game::updateParticles` が固定ステップ内で決定論的 xorshift（シードは `scene.seed`）により更新し、`buildDrawList` が既存の PBR パス用 `DrawItem` として追加（最大 512 粒）。`validate` が範囲を検査します。粒はセーブ対象外・`stateHash` 非影響、リセットで消去 |
| **ローカライズ / ゲームフロー** | `locales/ja.json`・`locales/en.json` のキー→文字列テーブル（HUD の `textKey`）。手動プレイはタイトル（`flow.titleScreen`: Space/Enter でスタート）→ プレイ → クリア → R リトライ、P でポーズ。手動プレイ・`watch` は 60Hz 実時間ペーシング |
| **コンポーネント** | `transform`, `color/emissive/emissiveIntensity`, `grid`, `solid`（静的箱コライダー）, `body`（動く球）, `collectible`, `trigger`（球トリガー）, `motion`（回転・上下） |
| **ゲームルール（デモ）** | 9 個の結晶を集めるとクリア。`R` でリセット |
| **手動プレイ** | `AIEngine.exe` 起動 → タイトル画面 → Space/Enter または **画面の「スタート」ボタンをマウスクリック**でスタート（「終了」ボタンあり）。WASD/矢印: 移動、Space: ジャンプ、Q/E: カメラ回転、P: ポーズ、R: リセット、F5: セーブ、F9: ロード、F3: デバッグ、F11: フルスクリーン切替、Esc: 終了。ポーズ画面の「再開」「リセット」、クリア画面の「もう一度」もクリック可能。ゲームパッド（XInput）: 左スティック移動 / 右スティックカメラ / A ジャンプ / Start リセット。キー割当・音量・画質は `settings.json`（Studio「設定」タブで編集） |
| **可視オートプレイ** | `AIEngine.exe watch` — AI ボットが実際にプレイする様子をウィンドウで表示 |
| **ヘッドレス自動テスト** | `AIEngine.exe sim` — ウィンドウも GPU も使わず高速に自動プレイし、合否とレポートを出力（トリガー/接触イベントも JSON に記録） |
| **入力スクリプト** | `--record-input <file>` で適用した全入力フレームを JSON 保存、`--input <file>` でボットの代わりに再生（同一 `stateHash` をビット一致で再現） |
| **ボット** | `greedy`（最寄り結晶へ）/ `idle`（何もしない・異常系確認用）/ `wander`（決定論的ランダム移動） |
| **スクリーンショット** | `watch --shots <dir>` で PNG 自動保存（WIC 使用）。AI が画像を読んで見た目を確認できる |
| **状態ログ / レポート** | JSONL の時系列ログ、合否チェック付き JSON レポート、軌跡ハッシュによる決定論検証 |
| **AIEngine Studio（GUI）** | ヒエラルキー / ビューポート / インスペクター / コンテンツ / プレイテスト / リプレイ / 設定 / レビュー / コンソール / AIメモ。再生・一時停止・1コマ送り、編集→JSON 保存、外部変更のライブリロード（シーン・テクスチャ/モデル・**シェーダ**）、ヘッドレス自動プレイ実行（下記）。コンテンツは PNG 画像プレビュー対応、インスペクターでテクスチャ/モデルパス・カメラリグ・`solid`/`trigger`・HUD/サウンド/フロー設定を編集可能。**コライダー可視化**、**HUD プレビュー**、**デバッグ情報オーバーレイ**、**リプレイタブ**（録画・再生・コマ送りスクラブ）、**設定タブ**（音量・言語・キー割当・セーブ/ロード）、**レビュータブ**（git status / diff --stat / 直近コミットの読み取り専用表示） |
| **開発・AI ループツール** | `AIEngine.exe validate`（シーン検証: エンティティ・HUD トークン/ボタン action・ローカライズキー・WAV 音源・テクスチャ/モデル参照・到達性警告）、`image-diff <a> <b>`（スクリーンショット差分: meanAbsDiff / rmse / 変更率 / bbox / 差分 PNG / JSON レポート）、`AIEngine.exe mcp`（stdin/stdout の Model Context Protocol サーバー: `validate_scene` / `run_playtest` / `capture_screenshot` / `image_diff` / `read_scene`）、クラッシュレポート（`reports/crash_*.txt`）、**移植性ガード** `tools\portability_check.bat`（開発 PC 固有の絶対パス・BOM・必須 vendored ファイル欠落を検査。CI でも実行） |
| **デバッグ / 録画** | 実行時デバッグオーバーレイ（手動プレイ・watch は **F3**、`--overlay`、Studio は「デバッグ情報」チェック: FPS・フレーム・プレイヤー座標/速度・収集/トリガー/接触/サウンド数・カメラ・音声ボイス数）。GIF 録画（`--gif <file> [--gif-fps 20]`: 320×180・固定 RGB332 パレット・内蔵 GIF89a/LZW エンコーダでループ GIF を出力） |
| **Steamworks フック** | `src/steam_bridge.*` が `steam_api64.dll` を実行時 LoadLibrary しフラット API（SteamAPI_Init / RunCallbacks / ISteamUserStats_SetAchievement 等）を解決。DLL / Steam クライアントが無ければ無効のまま通常動作。初回収集・クリアで実績解除を呼ぶ差し込み口（`ACH_FIRST_ORB` / `ACH_COLLECTOR_CLEAR`） |
| **CI / パッケージング** | `.github/workflows/ci.yml`（windows-latest で build → `validate --strict` → `playtest.bat` → 入力録画/再生の一致確認、レポートを artifact 保存）。`tools\package.bat`（ビルド → `dist\AIEngine-0.4.0-win64.zip` に exe・shaders・scenes・assets・locales・docs・README を同梱） |

### まだ無いもの（今後の候補）
- インタラクティブ UI キット（ボタン/メニュー操作・UI イベント）と OGG 音源（音は WAV のみ）
- 汎用の状態機械・タイマー・スポーン・シーン遷移（現状は結晶収集クリア＋トリガー/接触イベント・タイトル/ポーズ/クリアまで）、カプセル/メッシュ/複合コライダー
- アニメーションはクリップの再生と切替時のクロスフェードと GPU スキニング（Sprint 36）まで（ブレンドツリー・IK・モーフターゲット・ルートモーションは未対応）。TAA・自動露出などのポストプロセス、ライトごとの影、半透明テクスチャ・ソフトパーティクル（メッシュの α ブレンド透過は Sprint 17 で対応、glTF/GLB の透過は未対応）
- LOD、TAA（可変解像度・フルスクリーン・画質プリセット・内部解像度は Sprint 27、カスケードシャドウは Sprint 28、SSAO と HDR 環境マップ IBL は Sprint 29 で対応）
- Studio：ギズモ操作、マテリアル/アセットサムネイルの一覧表示、PR 承認待ちキューの直接連携（レビュータブは git status / diff / log の表示まで）
- Steamworks 実 SDK の組み込み（現状は動的ロードの差し込み口のみ）、実ゲームとしてのコンテンツ制作

---

## 必要な環境

- Windows 10/11（Direct3D 12 対応 GPU）
- Visual Studio（C++ ワークロード、CMake・Ninja 同梱。Community / Professional / Enterprise / BuildTools のいずれでも可）— `tools\build.bat` が `vswhere` で自動検出する
- 外部ライブラリは vendoring 済みのみ：**Dear ImGui（MIT）**、**cgltf（MIT）**、**Jolt Physics 5.7.0（MIT）**（`third_party/` 以下）。それ以外は Windows SDK のみでビルド可能

## ビルド

```bat
:: リポジトリを置いたフォルダの AIEngine へ移動（場所は各自の環境に合わせる）
cd /d <リポジトリの場所>\AIEngine
tools\build.bat
```

成功すると以下ができる：
- `build\bin\AIEngine.exe` … ランタイム（play / watch / sim）
- `build\bin\AIEngineStudio.exe` … エディタ GUI（Win32 GUI サブシステム、コンソールウィンドウなし）

`shaders/` と `scenes/` は自動で exe の隣にコピーされる。シェーダ（`shaders/basic.hlsl`）は**起動時に D3DCompile でコンパイル**されるので、シェーダだけの変更なら再ビルド不要。

## 実行

### ランタイム（`AIEngine.exe`）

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

| コマンド | 説明 |
|---|---|
| `AIEngine.exe [play] [--scene <file>] [--lang <ja\|en>] [--load-save <file>]` | 手動プレイ。タイトル画面 → Space/Enter でスタート。WASD/矢印: 移動、Space: ジャンプ、Q/E: カメラ回転、P: ポーズ、R: リセット、F5: セーブ、F9: ロード、F3: デバッグ表示、F11: フルスクリーン切替、Esc: 終了。`--width/--height` / `--fullscreen` / `--quality` / `--internal-res` / `--overlay` / `--gif <file> [--gif-fps <n>]` / `--gpu-debug` / `--warp` / `--no-cull` / `--cpu-skin` 対応。ゲームパッド対応（左スティック / 右スティック / A / Start） |
| `AIEngine.exe watch [options]` | 可視オートプレイ（60Hz 実時間）。`--bot`, `--frames`, `--shots <dir>`, `--shot-every <n>`, `--report`, `--log`, `--log-every`, `--input`, `--record-input`, `--lang`, `--load-save`, `--save-state`, `--width/--height`, `--fullscreen`, `--quality`, `--internal-res`, `--overlay`, `--gif <file>`, `--gif-fps <n>`, `--gpu-debug`, `--warp`, `--no-cull`, `--cpu-skin`。検証用 `--window-stress <n>`。`--shots` の PNG は出力解像度（既定 1280×720） |
| `AIEngine.exe sim [options]` | ヘッドレス自動テスト（最速・決定論的）。`--shots` 以外は watch と同じ。合格で終了コード 0、不合格で 1 |
| `AIEngine.exe validate [--scene <file>] [--strict] [--report <file>]` | シーン検証。エラー 0 で終了コード 0（`--strict` は警告も不合格）。`--scene` はカレント相対のソースを優先 |
| `AIEngine.exe image-diff <a.png> <b.png> [--threshold <mean>] [--report <file>] [--diff <out.png>]` | 2 画像のピクセル差分（平均絶対差・RMSE・変更率・変更 bbox）。閾値は meanAbsDiff（既定 2.5 / 0..255） |
| `AIEngine.exe mcp` | Model Context Protocol サーバー（stdin/stdout、改行区切り JSON-RPC 2.0）。ツール: `validate_scene`, `run_playtest`, `capture_screenshot`, `image_diff`, `read_scene` |
| `AIEngine.exe bench [options]` | 固定フレームの性能計測（垂直同期OFF・対応時は `ALLOW_TEARING`、フレームペーシングなし）。`--scene`, `--bot`, `--frames`（既定 600）, `--warmup`（既定 120）, `--width`/`--height`（描画解像度、既定 1280×720。ウィンドウは 1280×720 のまま）, `--quality`（既定 high。settings.json には依存しない）, `--internal-res`（50..100、未指定はプリセット既定）, `--report`, `--gpu-debug`, `--warp`, `--no-cull`, `--cpu-skin`。終了コードは正常計測 0、GPUエラー・例外 1（クリア成否は影響しない） |
| `AIEngine.exe --help` | 使い方 |

- `--bot <greedy|idle|wander>`（既定: `greedy`）
- `--frames <n>`（既定: 3600 = 60 秒）。クリア後 45 フレーム経過でも終了
- `--scene <file>`（既定: exe 隣の `scenes/collector.json`。相対パスは exe のフォルダ → カレントの順に解決）
- `--record-input <file>` … 実際に `Game::step` へ渡した入力を毎フレーム JSON に保存（`watch` / `sim`）
- `--input <file>` … 保存済み入力スクリプトをボットの代わりに再生（`watch` / `sim`）。例:
  `AIEngine.exe sim --bot greedy --record-input reports\greedy_input.json` → `AIEngine.exe sim --input reports\greedy_input.json`（同じ `stateHash` になる）
- `--lang <ja|en>` … HUD 文言の言語を上書き（既定は `settings.json` の `language`、無ければ `ja`）
- `--load-save <file>` … セーブファイル（例: `saves/slot1.json`）の状態から再開して実行（`play` / `watch` / `sim`）
- `--save-state <file>` … 実行終了時のシミュレーション状態をセーブファイルとして書き出し（`watch` / `sim`）。再開テストや AI の途中検証に使う
- `--gpu-debug` … D3D12 デバッグレイヤーを有効化（`play` / `watch` / Studio）。`ID3D12InfoQueue` の ERROR/CORRUPTION を毎フレーム読み出して標準エラーへ出し、1 件でもあれば終了コード 1（`[gpu-error] GPUエラーが N 件検出されたため終了します…`）。起動時・終了時のエラーも読む。Windows の「グラフィックス ツール」が必要で、無い場合は案内を出して停止する
- `--warp` … WARP（ソフトウェア GPU）を使う（`play` / `watch` / Studio）
- `--no-cull` … 視錐台カリング（カメラ側と影のライト側の両方）を無効にして画像を比較する（`play` / `watch` / `bench`）。インスタンシングは有効のまま
- `--cpu-skin` … スキン付きモデルの変形を GPU コンピュート（既定）ではなく CPU で行う比較用経路（`play` / `watch` / `bench`）。既定の GPU 経路と同じカリング・境界球・描画結果を使い、頂点変形の数値差だけを比較できます
- `--width <w> --height <h>` … `play` / `watch` はウィンドウのクライアントサイズ（既定 1280×720、両方同時指定、16..7680 / 16..4320。1920×1080・2560×1440・3840×2160 を指定可能）。`bench` は従来どおり描画解像度（ウィンドウは 1280×720 のまま）
- `--quality <low|medium|high|ultra>` … 画質プリセットを上書き（`play` / `watch` / `bench`。`play` の既定は `settings.json` の `quality`、無ければ `high`。`watch` / `bench` は `settings.json` の `quality`・`internalResolution` を読まず既定 `high` / 100%（`watch` のスクリーンショットを Studio の設定変更から独立させるため）、`--quality` / `--internal-res` で上書き可。`--quality` を指定して `--internal-res` を指定しない場合はプリセットの既定内部解像度になる）
- `--internal-res <50..100>` … 3D の内部解像度を％で上書き（`play` / `watch` / `bench`）。HUD・トーンマップ後 LDR・FXAA・最終出力は常に画面解像度
- `--fullscreen` … 枠なしフルスクリーンで起動（`play` / `watch`）。実行中は F11 で切替。`settings.json` の `fullscreen` は `play` 起動時に反映（`watch` は既定 1280×720 のまま）
- `--window-stress <n>` … `watch` の検証用オプション。1 フレームごとに 320×180〜1920×1080 のクライアントサイズ変更を n 回行い、途中で 2 回の最小化→復帰と 2 往復のフルスクリーン切替を挟む（各リサイズで `[resize]` ログを出力）。`--gpu-debug` と併用してリサイズ耐久を確認する
- GPU は `IDXGIFactory6::EnumAdapterByGpuPreference` で高性能 GPU を優先して選び、起動時に `[gpu] <GPU名>  debugLayer=on|off` を表示する（使えない環境では従来の列挙へフォールバック）
- `play` は Sprint 22 で計算と描画を分離: 1/60 秒固定ステップを実時間アキュムレータで最大4回/描画進め、描画は直前と現在を補間（`buildDrawList(out, alpha)` / `interpolatedCamera(alpha)`）。`settings.json` の `vsync`（既定 true）と `fpsLimit`（既定 0=無制限）で垂直同期・FPS上限を設定でき、Studio の設定タブからも変更可能。`watch` は従来どおり1計算=1描画。Sprint 27 の画質プリセット・内部解像度・フルスクリーンは「解像度と画質設定（Sprint 27）」を参照
- `bench` は `frameMs`（全体）、`cpuWorkMs`（計算と命令記録）、`gpuWaitMs`（フェンス待ち）、`presentMs`、`gpuMs`（影・不透明・半透明・粒子・リゾルブ・ブルーム・トーンマップ・FXAA・HUD のパス別と合計）を計測し、平均・p50・p95・p99・最大、描画命令数、三角形数、GPU名、解像度、Release/Debug、デバッグ有無、WARP有無を JSON レポートに出力する（GPU時間は `D3D12_QUERY_TYPE_TIMESTAMP`、完了済みフレームのみ読み出し）
- 負荷用シーンは `tools\make_bench_scenes.ps1` で生成する（`scenes\bench_1k.json` = 1,000エンティティ、`scenes\bench_5k.json` = 5,000エンティティ、`scenes\bench_lights.json` = 128 灯 + 35 エンティティ、`scenes\bench_anim_1.json` / `bench_anim_10.json` / `bench_anim_50.json` / `bench_anim_100.json` = `humanoid.glb` を 1 / 10 / 50 / 100 体、固定シードで別々の再生時刻・Idle/Walk で配置。固定シード）。bench_1k/5k は約半分がカメラ外。`bench_1k` / `bench_5k` / `bench_lights` / `bench_anim_*` は `--bot idle` で測る
- F3 デバッグ表示（Studio はデバッグ表示）に `cpu` / `gpu` 時間、`draws`（描画命令数）、`tris`（三角形数）を追加
- bench レポートに `cpuWorkBreakdown`（`simMs` / `buildDrawListMs` / `fileCheckMs` / `otherRecordMs`）と `gpuResources`（`srvSlotsInUse` / `textureResources` / `modelResources` / `textureReloads` / `modelReloads` / `shaderReloads`）を追加（Sprint 23）。Sprint 24 で `culled`（`view` / `shadow` のカリング数 `{mean,max}`）と `culling`（bool）を追加。Sprint 25 で `sceneLoadMs`（`preloadScene` 全体）・`mipGenMs`（ミップ生成の CPU 時間）・`mipTextures`（2 レベル以上のミップを生成したテクスチャ数。1x1 フォールバックは含まない）を追加し、play / watch / bench の起動ログにも `[assets] preload ... ms (mip generation ... ms, ... textures)` を出力する。Sprint 26 で `msaaSamples`（HDR シーンターゲットの MSAA サンプル数。既定デバイスで 4、非対応は 1）を追加し、`gpuMs` のパス別内訳を `resolve` / `bloom` / `tonemap` / `fxaa` に分割した（旧 `post` は廃止）。Sprint 27 で `quality` / `internalResolution` / `internalWidth` / `internalHeight` / `shadowMapSize` / `anisotropy` / `bloomLevels` と、`gpuResources` の `resolutionResources` / `resolutionCreates` / `resolutionReleases` / `resizeCount` を追加し、`[quality]` ログを出力する。Sprint 28 で `shadowCascades` を追加し、`[quality]` ログの影表記を `shadow=<size>x<size> cascades=<n>` に変更した。Sprint 35 で `lighting`（`maxSceneLights` / `activeLights` / `tileColumns` / `tileRows` / `maxLightsPerTile` / `tileReferences` / `maxLightsInTile` / `overflowTiles` / `overflowCandidates` / `fallbackUsed`）を追加した。Sprint 36 で `skinning`（`mode` = `gpu`|`cpu`、`skinnedCharacters`、`gpuDispatches`、`vertexCap`、`boneCap`、`skippedVertexCap`、`skippedBoneCap`、`cpuPrepareMs`、`dispatchRecordMs`）を追加した
- Sprint 23: テクスチャ・モデルのファイル確認を 0.5 秒キャッシュ、DrawItem を整数ハンドル化、SRV ヒープ 2048 化＋フェンス完了後の SRV 枠・リソース再利用、VB/IB の DEFAULT ヒープ化、シーン読み込み時の一括先読み（`preloadScene`）。ランタイムにもシェーダーホットリロードを追加（0.5 秒ごとに mtime 確認、両フェンス完了後に再初期化）。`SceneGpu::init` は全構築成功時のみ差し替えるトランザクション方式で、壊れたシェーダーでは旧パイプラインのまま継続しエラーを1回だけ表示（次回保存時に再試行）。Studio の `preloadScene` 失敗も1回だけ表示しシーン変更まで再試行しない
- Sprint 24: 境界球による視錐台カリング（カメラ用と影用は別判定。glTF は読み込み時に境界球を計算し、非一様スケールは最大倍率で保守的に拡大）。同じメッシュ・同じ素材の不透明物（手続きメッシュと glTF パート）と加算パーティクルを 4 スロットのインスタンス用 StructuredBuffer にまとめて `DrawInstanced` / `DrawIndexedInstanced` で描画。半透明は奥から手前の順を維持。`--no-cull` で ON/OFF の画像比較が可能
- Sprint 25: 全テクスチャのフルミップ生成（ベースカラーは 2.2 ガンマでリニア化してボックス縮小・法線は縮小後に正規化・ORM はチャンネル平均）、異方性フィルタ（`render.anisotropy`、既定 8、1..16 の整数、1 はトリリニア）、シェーダの法線を逆転置行列で変換（通常・インスタンス・glTF・半透明・影の法線押し出しに共通適用、倍率 0 はフォールバックして NaN なし）。詳細と計測は「テクスチャと法線（Sprint 25）」を参照

### 物理・カメラ・トリガー・入力リプレイ（Sprint 2）

- **コライダー**: `"solid": true` を付けたエンティティは `scale * 0.5` の静的ボックスコライダーになります（立方体メッシュ想定）。`"body"` を持つエンティティは半径 `radius` の動的球。床と不可視のアリーナ境界壁は `PhysicsWorld::init()` が自動作成します。
- **トリガー / 接触イベント**: `"trigger": { "radius": 2.5 }` を付けたエンティティは球トリガーとなり、プレイヤーが進入/離脱すると `triggerEvents`（`enter` / `exit`）が発生します。動的剛体や固体コライダー同士の接触は Jolt の `ContactListener` から `contactEvents`（`begin` / `end`、`entityA` / `entityB`、world = 床・壁）として記録されます。両方とも `sim` / `watch` のレポート JSON に含まれます。
- **カメラリグ**: シーン JSON の `camera.mode` で `follow`（既定・従来の固定追従）/ `thirdPerson` / `firstPerson` / `orbit` を選択。`thirdPerson` / `firstPerson` は `yawDeg`・`pitchDeg` を使い、再生中の `lookX/lookY` 入力（Q/E・右スティック）で回転します（入力はカメラ基準の移動に変換）。`thirdPerson` は `wallAvoid`（既定 true）で Jolt レイキャストにより壁の手前へカメラを引き寄せます。`firstPerson` は `eyeHeight`、`orbit` は `orbitSpeedDeg` を使用。どのモードでもシミュレーション結果（`stateHash`）は変わりません（入力が同じ場合）。
- **入力スクリプト JSON**: `{"version":1,"scene":"...","frameCount":N,"frames":[[x,z,jump(0|1),lookX,lookY], ...]}`。`Json::dump` の `%.9g` により float を完全往復でき、再生はビット一致します。
- **Studio「リプレイ」タブ**: 録画開始 → 手動/ボットで再生 → 録画停止して保存（`replays/studio_replay.json`、git 対象外）→「再生にリプレイ入力を使う」を ON にして再生、またはスライダー・前後ボタンで任意フレームまで再計算して一時停止（コマ送り確認）。「コライダーを表示」でビューポートにワイヤーフレームを重ねます（黄=固体箱 / 水=動的球 / 紫=トリガー / 緑=プレイヤー）。
- **インスペクター**: カメラ設定（モード・yaw/pitch/eyeHeight/wallAvoid/orbitSpeed）、物理学（動く球・固体コライダー・トリガーと半径）を編集して JSON に保存できます。

### HUD・サウンド・設定・セーブ・フロー（Sprint 3）

- **HUD JSON**: シーンに `"hud": { "widgets": [ ... ] }` を追加。ウィジェットは `type`（`text` / `rect` / `bar` / `button`）、`anchor`（`topLeft` `topCenter` `topRight` `center` `bottomLeft` `bottomCenter` `bottomRight`）、`pos` `[x,y]`（アンカー基準・1280×720 基準のピクセル。`size` は `rect`/`bar`/`button`）、`text`（テンプレート。`{collected}` `{remaining}` `{total}` `{time}` `{frame}` を展開）、`textKey`（`locales/<lang>.json` のキー。無ければ `text` を使用）、`fontSize`、`align`（`left`/`center`/`right`）、`color` / `background`（`[r,g,b,a]` 0..1）、`value` / `max`（`bar` のトークン名）、`visible`（`always` / `playing` / `cleared` / `notCleared` / `paused` / `title`）、`shadow`。**`button`** は `color`（通常の塗り）・`hoverColor`（ホバー時の塗り）・`textColor`（ラベル色）・`action`（`start` / `pause` / `resume` / `restart` / `quit` / `save` / `load`）を持ち、手動プレイ時にマウスでクリックできます（`hudHitTest()` が 1280×720 基準座標でホバー/押下/クリック対象を判定、`HudFrameInput::hoveredWidget` / `pressedWidget` で描画に反映）。描画は `HudGpu`（D3D12 2D パス）＋ `FontAtlas`（GDI で日本語グリフを 1024² アトラスへオンデマンド生成）で、`SceneGpu::record(..., const HudFrameInput* hud)` から 3D の後に重ねて描画します。Studio はチェックボックス「HUDを表示」でプレビューを切替できます。
- **サウンド**: シーンに `"audio": { "master": 0.85, "bgm": {"clip":"assets/sounds/bgm.wav","volume":0.3,"fade":1.0}, "sfx": { "collect": {"clip":"...","volume":0.75}, ... } }` を追加。クリップは 16bit PCM の WAV（`assets/sounds/` にサンプル同梱：`collect` / `jump` / `clear` / `trigger` / `bgm`）。`Game::step` は `SoundEvent{name,pos,volume}` を `Game::soundEvents` に追加し、`sim` / `watch` のレポート JSON の `soundEvents` に記録します（決定論・`stateHash` に影響なし）。ランタイム / Studio の再生時は XAudio2 で距離減衰付き再生、`AudioEngine::startBgm()/stopBgm()` でフェード/クロスフェードします。デバイスが無い環境では無音で続行します。
- **ローカライズ**: `locales/ja.json` / `locales/en.json` はフラットな `{ "key": "text" }` JSON。`Localization::tr(key, fallback)` で解決。言語は `settings.json` の `language` か起動時 `--lang` で切替（Studio は「設定」タブ）。
- **設定（`settings.json`・git 対象外）**: `masterVolume` / `bgmVolume` / `sfxVolume`（0..1）、`language`、`vsync`、`fpsLimit`、`quality`（`low` / `medium` / `high`(既定) / `ultra`）、`internalResolution`（50..100、キー省略時はプリセット既定）、`fullscreen`（既定 false、`play` 起動時に反映）、`keys`（`forward` `back` `left` `right` `jump` `camLeft` `camRight` `reset` `pause` `save` `load` に対する `"W"` `"Space"` `"F5"` などの VK 名）。ランタイム起動時と Studio 起動時に読み込み、Studio「設定」タブで編集すると保存されます。
- **セーブ（`saves/slot1.json`・git 対象外）**: `{ "version":1, "scene":"<scene name>", "savedAt":"...", "state": {...} }`。`Game::saveStateJson()` がプレイヤー位置/速度/向き/接地/カメラ yaw・pitch、取得済み結晶 ID、進入中トリガー ID、動く球の位置/速度、フレーム/時刻/クリア状態を保存し、`Game::loadStateJson()` が物理世界を作り直して復元します。再開後も同じ入力列なら同じ結果になることを確認済み（frame 250 から再開して未中断実行と同じ frame 628・同最終位置）。
- **ゲームフロー**: `"flow": { "titleScreen": true }` で手動プレイ開始時にタイトル画面（`visible:"title"` の HUD）を表示。Space/Enter/ゲームパッド A/Start で開始、P でポーズ（`visible:"paused"`）、R でリセット、クリア後は `visible:"cleared"` の HUD。`watch` / `sim` / Studio 再生はタイトル無しでそのまま開始します。
- **実時間ペーシング**: `play` / `watch` と Studio 再生は 1/60 秒刻みの実時間 60Hz にペーシングするようにしました（Present がブロックしない環境で 9 倍速になっていたのを修正）。`sim` は従来どおり最速です。

### 検証・差分・GIF・MCP・クラッシュ（Sprint 4）

- **シーン検証** — `AIEngine.exe validate [--scene <file>] [--strict] [--report <file>]`
  - エンティティ（重複 id、player が 1 つ、スケール正、アリーナ外・地下・未到達の可能性があるコレクティブル、solid と非 cube の警告、動く球+トリガーなど）、HUD（未知名プレースホルダ・bar トークン・`textKey` のロケール欠落・タイトル/クリア HUD の有無）、ローカライズ（`locales/*.json` の parse とキー照合）、音声（WAV が 16bit PCM か・ファイル存在・sfx イベント名）、アセット（PNG シグネチャ・glTF/GLB シグネチャ・存在）を検査。レポート JSON は `valid/errorCount/warningCount/counts/issues[]`。
- **画像差分** — `AIEngine.exe image-diff <a.png> <b.png> [--threshold 2.5] [--report r.json] [--diff out.png]`
  - WIC で PNG を BGRA にデコードし、`meanAbsDiff`（全チャンネル平均 |差|、0..255）、`rmse`、`similarity`、`diffPixels`/`changedRatio`（1 ピクセルの最大チャンネル差 > 16）、変更 bbox、`passed` を返す。`--diff` は 4 倍増幅の差分 PNG を出力。AI が「変更が意図した領域だけか」を数値で確認する用途。
- **MCP サーバー** — `AIEngine.exe mcp`
  - stdio 上の改行区切り JSON-RPC 2.0（`initialize` / `notifications/initialized` / `ping` / `tools/list` / `tools/call`）。stdout はプロトコル専用（バイナリモード、ログを出さない）。ツール:
    - `validate_scene {scene?}` → 検証結果 JSON
    - `run_playtest {scene?, bot?, frames?}` → ヘッドレス実行して Playtest レポート JSON（`passed` が false のとき `isError:true`）
    - `capture_screenshot {scene?, bot?, frames?, shotsDir?, overlay?, lang?}` → 子プロセスで `watch` を実行し、保存した PNG パス一覧とレポートを返す
    - `image_diff {a, b, threshold?}` → 差分レポート JSON
    - `read_scene {scene?}` → シーン JSON の生テキスト
  - MCP クライアント側の設定例: `command` = `AIEngine.exe` のフルパス、`args` = `["mcp"]`、`cwd` = `AIEngine` フォルダ。シーン相対パスはカレント（`AIEngine/`）優先で解決。
- **デバッグオーバーレイ / GIF 録画**
  - F3（play / watch）または `--overlay`、Studio は「デバッグ情報 (FPS/座標)」で、HUD と同じ 2D パスに `FPS / frame / t / player pos / vel / grounded / orbs / cleared / triggers / contacts / sounds / camera / audio voices / mode` と Sprint 21b の `cpu / gpu / draws / tris` を表示（`HudFrameInput::debugLines`）。
  - `--gif <file> [--gif-fps <n>]` で 320×180 のアニメーション GIF を録画（60/gifFps フレームごと + 最終フレーム、最大 900 フレーム）。固定 RGB332 パレット + 内蔵 GIF89a/LZW エンコーダ、NETSCAPE2.0 で無限ループ。Windows の画像デコーダで 44 フレーム GIF のデコードを確認済み。
- **クラッシュレポート** — `installCrashHandler()` を `AIEngine.exe` / `AIEngineStudio.exe` の起動時に設定。未処理例外で `reports/crash_<app>_<YYYYMMDD_HHMMSS>.txt` に例外コード・例外アドレス（モジュール+オフセット）・アクセス違反の read/write とアドレス・レジスタ・スタックトレース（モジュール+オフセット）を書き出す。`AIEngine.exe --crash-test` で意図的にアクセス違反を起こして配線を検証できる（終了コード 0xC0000005）。
- **Steamworks 差し込み口** — `SteamBridge` は `steam_api64.dll` を実行時 LoadLibrary し、`SteamAPI_Init` / `SteamAPI_Shutdown` / `SteamAPI_RunCallbacks` / `SteamAPI_SteamUserStats` / `SteamAPI_ISteamUserStats_SetAchievement` / `StoreStats` を GetProcAddress。DLL が無ければ `steam_api64.dll not found (Steam disabled)` と表示して通常どおり動作。プレイ/ watch 実行時に初回収集で `ACH_FIRST_ORB`、クリアで `ACH_COLLECTOR_CLEAR` を解除する。実 SDK の組み込みは未実施（差し込み口のみ）。
- **CI / パッケージング** — `.github/workflows/ci.yml` が windows-latest で **`portability_check.bat`** → build → `validate --strict` → `playtest.bat` → `--record-input` → `--input` 再実行を実行し、`AIEngine/reports/` を artifact に保存。`tools\package.bat`（または `tools\package.ps1 -Version x.y.z`）がビルド後に `dist\AIEngine-0.4.0-win64.zip` を作成（exe 2 本・shaders・scenes・assets・locales・docs・README・VERSION.txt）。
- **移植性ガード** — `tools\portability_check.bat`（`portability_check.ps1`）が、開発 PC 固有の絶対パス（ユーザーフォルダ・個人ドライブ・開発ユーザー名など）・UTF-8 BOM・必須の vendored/ソースファイル（Jolt の `Build/CMakeLists.txt` 等）の欠落を検査します。再起動前に tracked ファイルのみのクリーンクローンで `build.bat`・`playtest.bat`・`validate --strict`・`watch` 描画がすべて成功することを確認済みです。
- **Studio の仕上げ** — シェーダ `shaders/basic.hlsl` の mtime を 20 フレームごとに監視し、変更があれば `SceneGpu::init` でパイプラインを再構築してログに「シェーダを再読み込みしました」を出す（シーン JSON・テクスチャ/モデルに続きホットリロード完全版）。「レビュー」タブは `git status --short --branch` / `git diff --stat` / `git log --oneline -8` を読み取り専用で表示（180 フレームごと・更新ボタン、git は隠しウィンドウで実行）。

### フローイベント（Sprint 6）

- **シーン JSON**: `flow.events` に配列で記述します。各要素は `{ "when": "...", "action": "...", "target": "<entity id>", "at": [x,y,z] }`（`at` は `spawn` のとき省略可）。
  - `when`: `"time:<秒>"` / `"frame:<n>"` / `"collected:<n>"` / `"cleared"` は一度だけ発火。`"trigger:<entityId>:enter"` / `"trigger:<entityId>:exit"` は該当トリガーイベントのたびに発火。
  - `action`: `"activate"`（非アクティブ→表示）／`"deactivate"`（非表示。プレイヤーは不可）／`"spawn"`（非アクティブのエンティティを出現させ、`at` があればその位置へ移動。動く球は速度を初速に戻して Jolt ボディも移動、`solid` は静的コライダーも移動）。
  - エンティティに `"active": false` を付けると初期状態で非表示（`spawn` / `activate` で出現）。コレクティブルを遅延出現させる例：`orb_09` に `"active": false`、`flow.events` に `{ "when": "time:1.0", "action": "spawn", "target": "orb_09", "at": [0, 1, 0] }`。
- **決定論とセーブ**: フローイベントは `Game::step` 内で物理・収集・トリガー・クリア判定の後に評価され、一度きりの条件は `flowFired_` に記録されます。`saveStateJson()` は `flowFired`・`activeOverrides`（初期状態と異なる active）・`movedEntities`（`spawn ... at` で移動した非動的エンティティ）も保存し、`loadStateJson()` で復元します。フローで出現させたオブジェクトを含む状態からの再開も、未中断実行と同じ結果になることを確認済み（`time:1.0` で `orb_09` を中央にスポーン → frame 150 でセーブ → 再開して frame 669 / clearedFrame 624 / 最終位置が一致）。
- **検証**: `validate` は存在しない `target`・存在しない/トリガーでない `trigger:` 参照・プレイヤーの `deactivate` を error、初期アクティブな対象への `spawn` を warning にします。
- **当たり判定と再出現**: 非アクティブな `solid` エンティティは当たり判定も無くなり、`activate` / `spawn` で戻ります（後から現れる壁・消える扉に使えます）。取得済みのコレクティブルは `activate` / `spawn` しても再出現しません（取得数の二重加算を防ぐため）。
- **制限**: `deactivate` は描画・収集・トリガーを止めますが、動く球の Jolt ボディは残ります（動く球を物理ごと消す用途は未対応）。`bobAmp` 付きコレクティブルは y が定義位置基準で上下します（`spawn ... at` の x/z は有効）。フローからのシーン遷移（`nextScene`）は未実装で、次スライス候補。

### PBR マテリアルとライト（Sprint 7）

- **エンティティ**: `"metallic": 0..1`（既定 0＝誘電体）、`"roughness": 0..1`（既定 0.5）を追加。`color`（と `texture`）がベースカラー、`metallic` が 1 に近いほど拡散反射が減り環境反射が強くなります。値域外はロード時にエラー、`validate` でも検査します。glTF/GLB モデルはマテリアルの `metallicFactor` / `roughnessFactor` を使用します（エンティティの `metallic` / `roughness` は手続きメッシュ用）。
- **ローカルライト**: `render.lights` に最大 256 灯（`kMaxSceneLights`、Sprint 35）の配列。`{ "type": "point" | "spot", "pos": [x,y,z], "color": [r,g,b], "intensity": 2.0, "range": 10.0 }`。`spot` はさらに `dir`（照射方向）、`innerConeDeg`（既定 25）・`outerConeDeg`（既定 40、`0 <= inner < outer <= 89`）を持ちます。減衰は `(1 - dist/range)^2`、spot はコーン内を `smoothstep` で減衰。太陽光（`sunDir`）はシャドウマップ付き、ローカルライトは現状シャドウ無しです。ライトは StructuredBuffer（`t13`）に格納し、32×18 画面タイルごとのカリング（詳細は「多数のライト（Sprint 35）」）で評価します。
- **シェーダ**: `shaders/basic.hlsl` の `PSMain`。GGX 法線分布・Smith 幾何項・Schlick Fresnel による Cook-Torrance スペキュラ＋金属度に応じた拡散反射。IBL は半球アンビエント（拡散）＋`ambient` から作る空/地面グラデーションの環境反射（ラフネスで減衰）。色は従来どおり `color`・`ambient`・ライト色を sRGB 風としてリニア化し、フォグ→ACES 風トーンマップ→ガンマの順で出力します。
- **シーン例**: `collector.json` の `render.lights` に暖色ポイント・寒色ポイント・白スポットの 3 灯、柱/結晶/クリスタル/床/木箱/自機に `metallic` / `roughness` を設定しています。
- **制限**: 影は太陽光の 1 方向のみ（Sprint 28 で最大 4 カスケードのカスケードシャドウに対応、詳細は「影：カスケードシャドウ（Sprint 28）」）、ローカルライトは最大 256 灯（超過は `validate` が error、描画は先頭 256 灯）。タイルあたり最大 128 灯で、1 タイルでも超えたフレームは全ライト総当たりへフォールバックします。ライトごとの影は未対応です。

### 法線マップ・ORM テクスチャ（Sprint 8）

- **エンティティ**: `"normalTexture": "assets/textures/crate_normal.png"` と `"ormTexture": "assets/textures/crate_orm.png"` を任意で追加（手続きメッシュ用）。パスは cwd → exe 隣の順で解決し、WIC で BGRA デコードしてキャッシュします（ホットリロードは mtime 監視）。存在しない・PNG でない場合は `validate` が error、実行時は既定値へフォールバックします（法線はフラット、ORM は AO=1/roughness=1/metallic=0、警告を `takeAssetMessages()` に記録）。
- **法線マップ**: RGB を `*2-1` して接空間法線として解釈し、`worldPos` と `uv` のスクリーン微分から接ベクトル T / 従ベクトル B を生成して `normalize(T*x + B*y + N*z)` に変換（頂点タンジェント不要）。OpenGL 形式ではなく DirectX 形式（緑=+V 方向）を想定しています。
- **ORM マップ**: チャンネルは **R=AO / G=roughness / B=metallic**。指定したエンティティでは `metallic` / `roughness` のスカラー値より ORM を優先し、AO はアンビエント拡散と IBL スペキュラ（間接光）に乗算します。直接光（太陽・ローカルライト）は AO の影響を受けません。
- **シェーダ/ルートシグネチャ**: テクスチャレジスタ `t0`（ベース）・`t1`（シャドウ）に加え、`t3`（法線マップ）・`t4`（ORM）を追加。ルートシグネチャは descriptor table 4 本（param4..7）になりました。b2 の `gMaterial = (metallic, roughness, hasNormalMap, hasOrmMap)` でサンプリング有無を切り替えます。既定テクスチャは初期化時に SRV ヒープへ 1×1 で作成します。
- **デモ**: `crate_01` / `crate_02` に `crate_normal.png` / `crate_orm.png` を設定。`crate.png` の輝度からプランクの溝を法線に、彩度の低い金属バー・ビスを metallic にする ORM を生成しています（`assets/textures/crate_{normal,orm}.png`）。
- **glTF/GLB マップ（Sprint 15）**: モデルのマテリアルから `normalTexture`（緑チャネルは glTF の +Y 規約に合わせてシェーダ内で反転）と `metallicRoughnessTexture`（G=roughness / B=metallic。R は `occlusionTexture` が同じ画像を指すときだけ AO として使用）を読み込み、モデル描画でも法線マップ・ORM を適用します。テクスチャは GLB 埋め込み・data URI・外部画像に対応。`occlusionTexture` 単独の指定は未使用です（メタリック/ラフネステクスチャに AO が同梱されている ORM 前提）。glTF の metallic/roughness 係数はテクスチャがある場合 ORM 値で上書きされます（乗算ではなく置換）。一時的なデータ URI 埋め込み glTF（木箱テクスチャ＋法線＋ORM）で読み込み・描画を確認済みです。

### テクスチャと法線（Sprint 25）

- **ミップマップ**: すべてのテクスチャ（手続きメッシュ用 PNG と glTF の埋め込み/外部画像）で 1x1 までのフルミップチェーンを CPU で生成し、`GetCopyableFootprints` でサブリソースを一括アップロードします。ベースカラーは 2.2 ガンマでリニア化して 2×2 平均し、ガンマに戻して保存（シェーダの `toLinear` と一致）。法線マップは縮小後にベクトルを再正規化（ゼロ長は (0,0,1)）。ORM はチャンネルをそのまま平均します。テクスチャの用途は手続きメッシュでは `texture` / `normalTexture` / `ormTexture`、glTF ではプリミティブからの参照（baseColor / normal / ORM）で判定します。
- **異方性フィルタ**: `render.anisotropy`（整数 1..16、既定 8、既定値以外のみ `saveScene` が出力）。1 はトリリニア、2..16 は `D3D12_FILTER_ANISOTROPIC` で `MaxAnisotropy` にその値を使用。`s0` は静的サンプラから SAMPLER ヒープの記述子テーブル（ルートシグネチャ param10、16 スロット）に移し、`record()` が毎フレーム選びます。範囲外・非整数はロード時エラーと `validate` error。Studio のレンダー設定にスライダーがあります。
- **法線の逆転置変換**: `basic.hlsl` の `transformNormal()` がモデル行列の 3×3 線形部の余因子から `A^{-1}` を求め、法線を `n' = n * A^{-T}` として変換します。`VSMain`（通常・インスタンス・glTF・半透明の共通 VS）と `ShadowVSMain`（ワールド空間での法線押し出し）の両方で使用。行列式がほぼ 0 の倍率（X/Y/Z のいずれかが 0 など）や NaN/Inf は元の法線（正規化、ゼロなら +Y）へフォールバックするので NaN を出しません。法線マップのサンプル値も正規化してから TBN に適用します。
- **計測**: ミップ生成の CPU 時間は `[assets] preload ... (mip generation ...)` と bench レポートの `mipGenMs` で確認できます。collector / bench_1k / bench_5k で 10 回交互計測した中央値は、`preloadScene` がミップなし 22.95 / 22.90 / 22.80 ms → ミップあり 24.94 / 24.43 / 24.71 ms（+1.98 / +1.53 / +1.91 ms、うちミップ生成 2.07 / 2.08 / 2.10 ms）。生成データは `crate.png`（9 レベル）で L1 平均がリニア空間縮小と一致、`crate_normal.png` は各レベルの平均ノルム長 0.99986〜1.00095、`crate_orm.png` はチャンネル平均と一致することを集計で確認しました。
- **比較画像**: `reports/compare/sprint25/`（git 対象外）に `before_*.png` / `after_*.png` を保存しています（collector、bench_1k、近/遠の編み目床・木箱と XYZ 倍率の違う球・倍率 0・非一様スケール glTF を含む比較シーン）。`image-diff` の平均差は、法線修正後に `after` を再撮影して比較した値で collector 0.034、bench_1k 7.325（主に非一様スケール物の法線修正）、比較シーン 0.787。
- **制限**: ミップは CPU 縮小のため巨大テクスチャの読み込みは遅くなります（4096² 以上は未検証）。法線マップのミップ境界は GPU のトライリニア/異方性補間後に再正規化しない（ピクセルシェーダで最終 `n` は正規化）。glTF のテクスチャが複数用途で共有される場合は法線 > ORM > ベースカラーの順で 1 種類として扱います。

### HDR 描画（Sprint 26）

- **HDR シーンターゲット**: メイン 3D パス（空・不透明・半透明・加算パーティクル）を `R16G16B16A16_FLOAT` の `sceneColorMsaa_`（4x MSAA 対応時）または `sceneColor_`（1x）にリニア放射輝度で描画します。シェーダ（`PSMain` / `SkyPSMain` / `ParticlePSMain`）は中間段階で `grade()` / `toneMap()` / `saturate()` による最終色変換を行わず、発光も `saturate` せずリニアへ変換します。4x MSAA の対応判定は HDR 色形式（`R16G16B16A16_FLOAT`）と深度形式（`D24_UNORM_S8_UINT`）の両方で行い、非対応なら 1x にフォールバックします。標準の `ResolveSubresource` はリニア空間で 4 サンプルを平均するため、明るい輪郭のギザギザは目立たず、重み付け解決は入れていません。
- **最終順序**: **HDR シーン → ブルーム → 露出・トーンマップ・ガンマ・彩度・コントラスト → FXAA → HUD**。`record()` は `sceneColor_` を MSAA 解決 → `bloomPrefilterPso_`（ソフトニー付き輝度しきい値＋4 タップ）で半分の解像度へ → `bloomDownPso_`（13 タップ）で 1/4〜1/64 の 6 段へ段階的縮小 → `bloomUpPso_`（3×3 テント、`ONE + ONE` 加算ブレンド）で逆順に拡大して合成します。`TonemapPSMain` が HDR シーンとブルームを合成し、露出 → ACES 風トーンマップ → ガンマ → 彩度（Rec.709 ルーマ）→ コントラスト（表示空間 0.5 中心）を適用して `ldrTarget_`（`B8G8R8A8_UNORM`）へ書きます。**8bit 化はこのトーンマップパスだけ**です。`FxaaPSMain` が `ldrTarget_` に FXAA（FXAA 3.11 簡易版、±8 テクセル・2/4 タップ）を掛けて `offscreen_` へ出力し、HUD はその上に描画されます。`bloom <= 0` のときはブルーム段を省略し、トーンマップはブルームを参照しません。
- **発光強度**: エンティティ JSON に省略可能な `"emissiveIntensity"`（0..20、既定 1）を追加。シェーダは `toLinear(max(emissive.rgb, 0)) * (kEmissiveGain * emissiveIntensity)` を使い、1 より大きい値を HDR ブルームへ渡します。インスタンスデータは `float4 extra`（x = emissiveIntensity）を追加して 112 バイトストライドになり、レガシー描画は b2 の `gExtra.y` を使います。`scene.cpp` の load/save、`validate.cpp` の範囲検査、Studio インスペクターのスライダーを追加しました。
- **パラメータ既定値**: `render.bloom = 0.25`（0..3）、`render.bloomThreshold = 0.85`（0..1.5、露出前のリニア HDR 輝度しきい値）。旧 LDR 単一パスの見た目に近い控えめな値として選び、`collector.json` も同じ値に更新しました。`exposure`/`saturation`/`contrast` の意味と範囲は変わりません。
- **バインディング / 計測**: ポスト専用ルートシグネチャは `b5` ルート定数 16 dword（texelX, texelY, bloomStrength, bloomThreshold, fxaa, exposure, saturation, contrast, upWeight, 予備）＋ `t5` / `t6` の SRV テーブル 2 本 ＋ 静的サンプラ `s5`。`postSrvHeap_` は 8 記述子（`sceneColor_`・ブルーム 6 段・`ldrTarget_`）、RTV ヒープは 9 個（`offscreen_`・HDR シーン・`ldrTarget_`・ブルーム 6 段）。`postPso_` を 5 本（`bloomPrefilterPso_` / `bloomDownPso_` / `bloomUpPso_` / `tonemapPso_` / `fxaaPso_`）に分割しました。GPU タイムスタンプは Sprint 29 で 22 個（11 パス × 開始/終了: `shadow` / `depth` / `ao` / `opaque` / `transparent` / `particle` / `resolve` / `bloom` / `tonemap` / `fxaa` / `hud`）に拡張し、bench レポートの `gpuMs` は同じパスキーと `total` を出力します。
- **比較画像**: `reports/compare/sprint26/`（git 対象外）に `before_*.png` / `after_*.png` を保存しました（`collector`、明るい結晶＝`emissiveIntensity` 3〜4.5、影の中、空、半透明、粒子）。Sprint 25 の法線正規化修正を取り込んだ後に、before は修正後の Sprint 25 exe、after はマージ後の exe で両方を撮り直しています。既定の collector は画面全体の平均輝度 27.73 → 29.92、彩度 0.451 → 0.452 で、白飛び・暗転・色抜けはありません。明るい結晶と粒子は HDR ブルームで明部だけが広がり、影・空・半透明は控えめな変化に収まっています（image-diff meanAbsDiff: crystal 11.40、particles 4.49、collector 2.36、transparent 1.22、sky 0.273、shadow 0.144）。
- **ベンチ（1920×1080・Release・600 frames・warmup 120・before/after 交互 5 回、中央値）**: frameMs p50 / p95 は collector 0.544→0.547 / 1.196→1.197 ms、bench_1k 0.703→0.723 / 1.197→1.191 ms、bench_5k 1.312→1.386 / 1.488→1.554 ms。p50 の最大/最小は変更前 1.05 / 1.02 / 1.00、変更後 1.05 / 1.01 / 1.01 で安定。増えた GPU 時間（p50）は `resolve` 約 0.045〜0.059 ms、`bloom` 約 0.050〜0.052 ms、`tonemap` 約 0.020 ms、`fxaa` 約 0.033〜0.037 ms（旧 `post` 0.146〜0.163 ms と比べ合計ほぼ同等）。HDR ターゲット化で `opaque` が +0.008〜+0.080 ms。描画命令数は 12 本増（collector 54.4→66.4、bench_1k 92→104、bench_5k 209→221、いずれも mean）。30 回すべて exit 0、`gpuErrors` 0、測直前/直後の nvidia-smi は GPU 使用率 0%（1 回のみ 1%）・VRAM 1876 MiB・他に GPU を使うゲーム等なし。
- **制限**: TAA・自動露出は未対応（SSAO と HDR 環境マップ IBL は Sprint 29、カスケードシャドウは Sprint 28 で対応）。ブルームは固定 6 段、MSAA 解決は標準のリニア平均、FXAA はトーンマップ後の LDR のみ。Studio のスライダー操作・保存の GUI 動作と RTX 4060 Ti 以外の実機は未確認です。

### 解像度と画質設定（Sprint 27）

- **ウィンドウ / フルスクリーン**: ランタイムのウィンドウはリサイズ可能（`WS_OVERLAPPEDWINDOW`、クライアントサイズは `WM_SIZE` に追従）。`--width/--height` で 720p〜4K（最大 7680×4320）のクライアントサイズを指定できます。`WM_GETMINMAXINFO` で最大トラッキングサイズを 8192² に緩めているので、1080p モニタでも 1440p/4K のウィンドウを作って画面外にはみ出したままレンダリングできます（モニタに収まるサイズの枠なしフルスクリーンは `F11` または `--fullscreen`、`F11` で元のウィンドウ位置・サイズ・スタイルへ戻ります）。最小化でクライアントサイズ 0×0 になっている間は描画をスキップし、復帰時にリサイズして描画を再開します。
- **画質プリセット**（`settings.json` の `quality`。既定 `high` = 4 カスケードシャドウ・AO・環境マップ対応を含む高画質設定。`--quality` で上書き可）:

| プリセット | 内部解像度の既定 | MSAA（要求。非対応は 1x） | FXAA | ブルーム | 異方性フィルタ | 影（カスケード数 × 解像度） | AO（SSAO） | HDR 環境マップ IBL |
|---|---|---|---|---|---|---|---|---|
| `low` | 50% | 1x | OFF | OFF | 1x（トリリニア） | 2 × 1024² | OFF | OFF |
| `medium` | 75% | 1x | シーン設定に従う（既定 ON） | ON・4 段（1/2〜1/16） | 4x | 3 × 2048² | ON（シーン設定） | シーン設定に従う（既定 OFF） |
| `high`（既定） | 100% | 4x | シーン設定に従う（既定 ON） | ON・6 段（1/2〜1/64）・シーンの強度/しきい値 | 8x | 4 × 2048² | ON（シーン設定） | シーン設定に従う（既定 OFF） |
| `ultra` | 100% | 4x | シーン設定に従う（既定 ON） | ON・6 段・シーンの強度/しきい値 | 16x | 4 × 4096² | ON（シーン設定） | シーン設定に従う（既定 OFF） |

  - `internalResolution`（50..100、キー省略時はプリセット既定）を指定すると 3D 内部解像度だけをプリセットから上書きできます。Studio の「設定」タブで画質プリセット・内部解像度・「フルスクリーンで起動」を編集して保存できます（Studio のビューポートプレビューは高画質相当のまま、ランタイム `play` に反映）。`watch` は `bench` と同じく `--quality` / `--internal-res` の指定が無ければ常に `high` / 100% に固定し、`settings.json` の画質設定には従いません（比較用スクリーンショットが Studio 側の画質変更で変わらないようにするため）。`play` は従来どおり `settings.json` の画質設定を読みます。
  - 異方性フィルタは、シーンが `render.anisotropy` を既定値 8 以外に指定している場合はシーン値を優先します（プリセットの異方性はシーン値が既定の 8 のときだけ適用）。
  - Sprint 29 の AO と環境マップもプリセットで制御します: `low` は `ao`・`environmentMap` を強制的に無効（AO なし・環境マップなし）、`medium`/`high`/`ultra` はシーン設定に従います（シーンの `render.ao` が既定 0.6、`render.environmentMap` が既定 false なので、環境マップを指定していない既存シーンは従来の手続き IBL のままです）。
  - **3D 内部解像度**: HDR の 3D 描画・MSAA・深度・ブルームは `round(出力サイズ × 内部解像度%)` でレンダリングし、トーンマップで出力解像度の `ldrTarget_` へアップスケール、FXAA は出力解像度で実行、HUD は常に出力解像度（`width × height`、UI スケールは高さ/720）で描画します。`watch --shots` の PNG は既定で 1280×720 のまま、内部解像度を下げてもファイルサイズ・解像度は出力解像度です。
  - **既定値の互換（Sprint 27 時点の記録）**: Sprint 28 より前は、`quality=high`・`internalResolution=100`・影 2048²・ブルーム 6 段・異方性 8・MSAA 4x・FXAA/ブルームはシーン値という Sprint 26 と同じ条件だったため、Sprint 26 の collector watch 90 フレームの `final.png` と image-diff で meanAbsDiff 0.0000（0 px）の完全一致を確認しています（merge `67e7e24` より前）。`origin/feature/integrate-sprint21-26`（#25〜#33・#32 パーティクル強化を含む）の取り込み後は、#32 のパーティクル重力・抗力・フェード `(1-age/life)^2` により collector watch 90 の差分が meanAbsDiff 0.1375 / changed 0.204%（1882 px、bbox [824,238,1029,323] のパーティクル領域）となりました（#32 による意図した変化。パーティクル以外の描画条件は同一）。`watch` は `settings.json` の画質設定を読まず既定 `high` / 100%（`bench` と同じ）で、`play` は `settings.json` の `quality` / `internalResolution` を使用します。
- **カスケードシャドウによる見た目の変化（Sprint 28）**: `high` は Sprint 27 までの単一 2048² 影マップから 4 カスケード × 2048²＋比較サンプラ PCF に切り替わります。近景の影は精細かつ縁が柔らかくなり、画面外の物体（カメラの後ろの壁など）の影も見える範囲へ落ちるようになります（collector watch 90 の Sprint 27 exe との image-diff は meanAbsDiff 0.0172 / 3 px、影の縁のみの差）。詳細と検証結果は「影：カスケードシャドウ（Sprint 28）」を参照してください。
- **リサイズで作り直す解像度依存リソース（一覧）**:

| リソース | サイズ | 所有者 | リサイズ時 |
|---|---|---|---|
| `sceneColor_`（HDR 1x/RESOLVE 先） | 内部解像度 | SceneGpu | 解放→再作成（postSrv SRV 更新） |
| `sceneColorMsaa_`（HDR 4x MSAA、msaa>1 のとき） | 内部解像度 | SceneGpu | 解放→再作成 |
| `depth_`（D24_UNORM_S8_UINT、MSAA サンプル数一致） | 内部解像度 | SceneGpu | 解放→再作成（DSV 更新） |
| `depthLinear_`（Sprint 29: 1 サンプル深度プリパス、R32_TYPELESS / DSV D32_FLOAT / SRV R32_FLOAT） | 内部解像度 | SceneGpu | 解放→再作成（DSV5 / t10 SRV 更新） |
| `aoTarget_`（Sprint 29: ハーフ解像度 SSAO 可視率、R8_UNORM） | 内部解像度の 1/2 | SceneGpu | 解放→再作成（RTV9 / t11 SRV 更新） |
| `aoBlurTarget_`（Sprint 34: ハーフ解像度 SSAO 横ぼかしの一時ターゲット、R8_UNORM） | 内部解像度の 1/2 | SceneGpu | 解放→再作成（RTV10 / t12 SRV 更新） |
| `ldrTarget_`（トーンマップ後 8bit） | 出力解像度 | SceneGpu | 解放→再作成（RTV / postSrv SRV 更新） |
| `bloomMips_[0..5]`（HDR ブルーム各段 1/2〜1/64） | 内部解像度基準 | SceneGpu | 6 枚すべて解放→再作成（RTV / postSrv SRV 更新） |
| `offscreen_`（FXAA+HUD 最終出力） | 出力解像度 | SceneGpu | 解放→再作成（RTV0 / Studio ビューポート SRV 更新） |
| `backbuffers_[0..1]`（スワップチェーン） | 出力解像度 | Renderer | 両バッファのフェンス完了を待って `ResizeBuffers`→再取得 |
| `readback_`（スクリーンショット読み戻し） | 出力解像度（rowPitch 256B 境界） | Renderer | 解放→再作成 |

  作り直さないもの: 影マップ `shadowMap_`（Sprint 28: カスケード数（1..4）と解像度（1024²/2048²/4096²）は初期化時にプリセットで決まり、リサイズでは保持。`Texture2DArray` のスライスごとに DSV を持ち、描画・クリアはカスケードごとの単一スライス DSV で行う）、テクスチャ（`textures_` / SRV ヒープ）、glTF モデル（`models_` / VB・IB）、手続きメッシュ VB、HUD のグリフアトラスと頂点リング、シェーダ・PSO・ルートシグネチャ、サンプラヒープ、Frame/Instance/Timestamp バッファ、Sprint 29 の環境マップ（env/irradiance キューブと BRDF LUT、および srvHeap_ の予約記述子 4..27）、ディスクリプタヒープ本体（RTV/DSV/postSrv と Sprint 29/34 の t7..t12 予約 SRV の記述子だけを新しいリソースへ付け替え）。リサイズは `Renderer::resize()` が両バックバッファのフェンス完了を待ってから `ResizeBuffers` と `SceneGpu::resize()` を呼び、`SceneGpu::resize()` は上表の SceneGpu 分だけを解放・再作成します。GPU リソース数は `SceneGpu::liveResolutionResources()`（Sprint 29: msaa4 時 13、msaa1 時 12 → Sprint 34 の AO ぼかし用ターゲット追加で msaa4 時 14、msaa1 時 13）で常に一定、`[resize]` ログに `resolutionResources=` / `creates=` / `releases=` を出力します。
- **マウス当たり判定**: `hudHitTest()` は現在のウィンドウクライアントサイズ（= 出力解像度）と高さ/720 スケールで判定するため、ウィンドウリサイズ・フルスクリーン・内部解像度変更後も HUD の見た目とクリック位置が一致します。
- **検証（Sprint 27）**: `watch --bot greedy --frames 700 --window-stress 120 --gpu-debug` で 120 回のリサイズ（+フルスクリーン由来 2 回）・最小化→復帰 2 回・フルスクリーン on/off 4 回を実行し、exit 0・PASS 9/9・`stateHash=f3dd4c07d56f5920`・stderr 空（GPU エラー 0）・全 `[resize]` 行で `resolutionResources=11` 一定（creates-releases=11）を確認。1080p ウィンドウで内部 50% にした `play` を外部から 1920×1080 へリサイズし、タイトルの「スタート」ボタンとポーズ中の「再開」ボタンのクリックがそれぞれ `[play] start (click)` / `[play] resumed (click)` になることを確認しました。1920×1080・2560×1440・3840×2160 の PNG 出力と、内部 50/75/100% の `[quality] internal=` ログ（960×540 / 1440×810 / 1920×1080 at 1080p）も確認済みです。
- **GPU 時間（1080p / 1440p / 4K × 内部解像度 50 / 75 / 100%）**: Sprint 27 では他プロセス（`League of Legends` / `LeagueClientUxRenderer` / `TFTClient-Win64-Shipping.exe`）が GPU を使用し続けたため保留でした。Sprint 34（2026-12-27 00:47〜01:17）に再測定を試み、5 分おきに最大 30 分待ちましたが `TFTClient-Win64-Shipping.exe`（+ `Riot Client.exe`）が GPU を使用したままだったため、終了させずに**再測定も「保留（GPU 使用中のプロセス名: TFTClient-Win64-Shipping.exe / Riot Client.exe）」**とし、**性能の合否は未確認**です。下記は同じ条件（`bench --scene scenes\bench_1k.json --bot idle --frames 600 --warmup 120 --width W --height H --internal-res P`、Release・既定 high・debug layer なし、各 1 回、9 回すべて exit 0・gpuErrors 0・`resolutionResources=14`・draws 224）で取得した現行コード（Sprint 34 後）の参考値です。nvidia-smi は各計測の直前・直後に取得し、GPU 使用率 24〜82%・VRAM 3473 MiB・他プロセス使用中でした。

| 出力解像度 | 内部解像度 | 内部 3D 解像度 | gpuMs total p50 / p95 (ms) | frameMs p50 / p95 (ms) | opaque p50 | resolve p50 | bloom p50 | tonemap p50 | fxaa p50 |
|---|---|---|---|---|---|---|---|---|---|
| 1920×1080 | 50% | 960×540 | 1.038 / 4.074 | 1.229 / 4.725 | 0.297 | 0.024 | 0.040 | 0.036 | 0.069 |
| 1920×1080 | 75% | 1440×810 | 1.406 / 4.705 | 1.595 / 5.069 | 0.450 | 0.042 | 0.056 | 0.034 | 0.066 |
| 1920×1080 | 100% | 1920×1080 | 1.812 / 5.186 | 2.042 / 5.506 | 0.686 | 0.070 | 0.080 | 0.033 | 0.061 |
| 2560×1440 | 50% | 1280×720 | 1.307 / 4.400 | 1.525 / 4.855 | 0.367 | 0.035 | 0.049 | 0.060 | 0.112 |
| 2560×1440 | 75% | 1920×1080 | 1.822 / 5.048 | 2.091 / 5.560 | 0.678 | 0.068 | 0.078 | 0.055 | 0.102 |
| 2560×1440 | 100% | 2560×1440 | 2.565 / 5.755 | 2.845 / 5.960 | 1.058 | 0.132 | 0.119 | 0.051 | 0.093 |
| 3840×2160 | 50% | 1920×1080 | 2.033 / 5.230 | 2.379 / 5.704 | 0.677 | 0.068 | 0.078 | 0.121 | 0.221 |
| 3840×2160 | 75% | 2880×1620 | 3.135 / 6.052 | 3.525 / 6.212 | 1.254 | 0.171 | 0.146 | 0.118 | 0.191 |
| 3840×2160 | 100% | 3840×2160 | 4.686 / 7.219 | 5.137 / 7.633 | 2.167 | 0.287 | 0.224 | 0.152 | 0.167 |

  - 参考値の傾向: 内部解像度 50% で opaque が 100% の約 4 割、resolve / bloom が約 1/3、fxaa が約 1/2 に減ります。draws は全行 224（AO ぼかしの 2 パスとテクスチャ/AO 描画追加分を含む）で不変、`resolutionResources` は 14 です。GPU が空いている状態での正式計測と性能合否は**未確認**です（再試行時も `TFTClient-Win64-Shipping.exe` / `Riot Client.exe` が使用中で保留）。

### 影：カスケードシャドウ（Sprint 28）

- **構成**: 太陽光の影を最大 4 カスケードの `Texture2DArray`（`R32_TYPELESS`・DSV `D32_FLOAT` / SRV `R32_FLOAT`、1 スライス = 1 カスケード）に描画します。解像度と枚数は画質プリセットから決まり、`low` = 2 × 1024²、`medium` = 3 × 2048²、`high`（既定） = 4 × 2048²、`ultra` = 4 × 4096²。スライスごとに単一スライス DSV（DSV ヒープ slot 1..4）を作成し、描画・クリアはカスケードごとにその DSV をバインドして行います（アレイ DSV を 1 つだけ使うと slice 0 にしか書けないため）。`SceneGpuOptions{internalResolution, requestedMsaa, shadowMapSize, shadowCascades=4, bloomLevels}`、`SceneGpu::shadowCascades()`、`QualityProfile::shadowCascades` を追加しました。
- **分割と行列**: カメラの near 0.1〜far 250 を実用分割（`kShadowSplitLambda=0.65`、log と均等の混合）で分割し、4 枚時はカメラ視点深度で約 22.4 / 47.0 / 88.6 / 250 m です。ライトビューは太陽方向に固定距離 300 で置いた固定ビュー行列（カメラに依存しない）とし、各カスケードのカメラ部分視錐台（ブレンド用に手前の帯だけ前のスプリットより手前から開始）から正方形オルソ範囲を求めます。Sprint 34 で 8 隅のライト空間 AABB をやめ、**視錐台スライスの外接球**（中心はカメラ前進軸上で `min(0.5*(near+far)*(1+scaleSq), sliceFar)` に制限し、半径は手前と奥の四隅距離の大きい方。半径はカメラの fov/aspect と sliceNear/sliceFar だけで決まる）から extent = 2 × 半径を計算し、`kShadowExtentQuantum = 1/16` 単位に切り上げるようにしました（カメラの向きでテクセルサイズが変わらず、テクセルスナップが常に効く）。範囲の中心は外接球中心のライト空間 XY を**影テクセル単位に丸め**（`floor(center/texel+0.5)*texel`）、テクセル格子をカメラ移動で揺らさないようにしました。ライト空間の奥行きは外接球の Z 範囲から太陽側へ `kShadowCasterDepthMargin=150` 広げて画面外・カメラ後方の投射体も含めます。奥行きバイアスはワールド空間一定（0.16 m 相当）をカスケードの奥行き範囲で正規化して `cascadeBias[c]` に持たせ、`ShadowVSMain` の法線押し出し（0.04 × 0.6 = 0.024 m）と併用します。
- **境目のブレンド**: `PSMain` の `sampleShadow()` はカメラ前方（`gCamUp × gCamRight`）への視点深度でカスケードを選び、スプリット手前の幅（前カスケードの 15%、`kShadowBlendFraction=0.15`）で次カスケードと `smoothstep` 補間します。次カスケードの部分視錐台はその帯だけ手前まで含むので、両方の影マップが帯をカバーします。
- **比較サンプラ PCF**: 各カスケードで `gShadowMap.SampleCmpLevelZero(gShadowSampler, float3(uv, cascade), depth)`（`s1` 比較サンプラ、`LESS_EQUAL`、リニア、境界白）を 3×3 に取り、9 タップ平均を返します。Sprint 1 から宣言だけして未使用だった `s1` をここで使用するようになりました。`gShadowParams.y` は予約、x=1/影マップ解像度、z=法線オフセット、w=有効フラグです。
- **Frame 定数（256 float 全て使用）**: `FrameConstants` を `viewProj` → `lightViewProj[4]`（64 float）→ … → `sunColor` → `cascadeSplits[4]` / `cascadeParams[4]`（x=カスケード数、y=ブレンド幅） / `cascadeBias[4]` の順にし、合計ちょうど **256 float = 1024 バイト/スロット**（`kFrameCbFloats=256` のまま 64 float の倍数・256 バイト境界を維持）。`static_assert(sizeof(FrameConstants) == kFrameCbFloats * sizeof(float))` と 256 バイト境界の `static_assert` を置き、HLSL `cbuffer Frame` も同じ順序・同じ配列にそろえました。ルート CBV のスロット先頭は従来どおり 256 バイト境界です。
- **ルートシグネチャ / 描画**: param11 にルート定数 `b7`（4 dword = 有効カスケードのスライス番号 + 予備）を追加し、合計 49 DWORD（≤ 64）。`ShadowVSMain` は `gLightViewProj[gShadowCascade]` でクリップ位置を計算します。影パスは各カスケードごとに単一スライス DSV をクリア・バインドし、そのカスケードのライトフラスタムでカリングした投射体（インスタンスバッファは影領域を `4 × kInstanceCapacity` に拡張し、カスケードごとにサブ範囲を割り当て）を描画します。影パス以外の PSO（1x 深度専用）は変更ありません。使用量超過時は従来の個別描画へフォールバックします。
- **カスケードごとの影カリング**: 投射体（手続きメッシュ・glTF パート）を先に収集し、各カスケードのライト側オルソ 6 平面（`extractFrustumPlanes(cascadeVP[c])`）に対して境界球で判定します。画面外の物でも、そのカスケードのライト側範囲に入っていれば影を落とすので消えません（`kShadowCullMargin=0.05` で法線押し出し分をカバー）。`--no-cull` はカメラ側と全カスケードの影カリングを両方無効にします。`culledShadow` はカスケード×投射体の判定単位のため、4 カスケードでは単一影マップ時代より増えます（例: bench_5k mean 4543 → 8511）。
- **検証（実行済み・2026-12-25）**:
  - `tools\build.bat` OK / `tools\playtest.bat` ALL OK（greedy PASS 9/9・628 frames・`stateHash=f3dd4c07d56f5920`、決定論一致、idle FAIL）/ `validate --scene scenes\collector.json --strict` PASS（entities=26, errors=0, warnings=0）/ `tools\portability_check.bat` OK（80 files）。
  - `--gpu-debug` 付きで `watch --bot greedy --frames 700` は exit 0・PASS 9/9・hash 同一・stderr 空（GPU エラー 0）。`watch --frames 90` はプレイテスト不合格メッセージのみで GPU エラー 0。`--quality low/medium/high/ultra` の watch 90 はすべて GPU エラー 0（ログ: low `shadow=1024x1024 cascades=2`、medium `2048x2048 cascades=3`、high `2048x2048 cascades=4`、ultra `4096x4096 cascades=4`）。WARP `bench --frames 10 --gpu-debug` は exit 0・gpuErrors 0（Shadow アレイ経路も動作）、`play --gpu-debug` 3 秒生存・stderr 空、`AIEngineStudio.exe --gpu-debug` 5 秒生存・stderr 空。
  - **カリング ON/OFF の画像比較**（`--no-cull`、image-diff）: collector watch 700 = 0.0000（0 px）、offscreen_caster シーン（カメラの後ろ z=17 の高さ 18 の壁の影が見える床へ落ちる） = 0.0000（0 px）、bench_1k / bench_5k watch 30 = 各 0.0000（0 px）。`reports/compare/sprint28/before_offscreen_caster.png` / `after_offscreen_caster.png` で画面外の壁の影が残ることを目視確認しました。
  - **連続 30 枚のカメラ移動テスト**: 専用シーン（柱・ブロック・影の明確な床）で入力スクリプト `x=0.05`（0.35 m/s 相当でカメラが少しずつ移動）を 60 フレーム再生し、定速区間の連続 30 枚（frame_00030〜00059）を取得。影の縁を 1 行の輝度プロファイルからサブピクセル追跡すると、縁位置 651.678 → 642.611 px が滑らかに移動し、3 次多項式フィット残差 RMS 0.011 px・最大 0.022 px、フレーム間変化 -0.342〜-0.279 px/フレーム、2 次差分 RMS 0.033 px・最大 0.061 px、影の無い床の平均輝度は 109.11〜109.25（標準偏差 0.039）で安定。テクセルスナップによる揺れは検出されませんでした（画像は `reports/compare/sprint28/stab_seq/`、数値は `stability_stats.txt`）。
  - **カスケードの境目**: 影がスプリットを横切る `cascade_boundary` シーン（4 枚時スプリット 0 ≈ 画面 y319、スプリット 1 ≈ y97）で、境目をまたぐ影の床 25 列について y91〜y103 の平均輝度が 42.6〜44.6 と滑らか（境目での段差なし）、床中央値も 109.33/109.67 で一定。`analyze_seam.py` / `seam_stats.txt`。目視でも線は見えません。
  - **倍率 0.05〜3 の影の大きさ**: Sprint 25 の `reports/compare/sprint25/shadow_compare.json`（球・立方体・ひし形 × 倍率 0.05/0.1/0.42/1/3 と床）で撮影。before（Sprint 27 exe）との image-diff は meanAbsDiff 0.0963 / 906 px（0.098%、差は影の縁のみ）。影の位置・長さは倍率に比例し、0.05 の極小物は画面で 1〜2 px の物体に対し影も 1 px 程度、0.1 以上は形状が分かる影として確認（`reports/compare/sprint28/crop_after_shadow_scale.png` / `crop_after_tiny.png`）。
  - **変更前後画像**: `reports/compare/sprint28/`（git 対象外）に `before_<舞台>.png` / `after_<舞台>.png` を保存。`near`（近景の球・立方体・ひし形、meanAbsDiff 0.0644 / 1266 px・0.137%）、`far`（遠景 12 物体・20〜60m の影、0.1486 / 931 px・0.101%）、`diagonal_sun`（低い斜めの太陽による長い影、0.0805 / 810 px・0.088%）、`offscreen_caster`（0.0275 / 516 px）、`cascade_boundary`（0.0551 / 604 px）、`shadow_scale`（0.0963 / 906 px）、`collector`（0.0172 / 3 px）を収録。差分はすべて影の縁（PCF の柔らかさ・近景解像度）に集中し、配置・色・ゲーム状態は不変です。画像比較シーンと解析スクリプトも同じフォルダにあります。
  - **GPU 時間（増加分をパス別・1920×1080・Release・high・デバッグレイヤーなし・600 frames・warmup 120・before/after 交互 5 回の中央値）**: 測る直前と直後に毎回 `nvidia-smi` を確認し、GPU 使用率 0〜1%、VRAM 1996 MiB、他に GPU を使うプロセスなし（30 回すべて exit 0・gpuErrors 0、p50 最大/最小は変更前 1.099 / 1.025 / 1.004、変更後 1.046 / 1.020 / 1.030 で安定）。詳細 (`reports/compare/sprint28/bench_summary.txt`) の主な値:

| シーン | frameMs p50 / p95 (前→後) | gpuMs total p50 (前→後) | shadow p50 | opaque p50 | transparent | resolve / bloom / tonemap / fxaa / hud | draws mean |
|---|---|---|---|---|---|---|---|
| collector | 0.5423→0.6080 / 1.1801→1.1595 | 0.4035→0.4649 (+0.0614) | 0.0113→0.0481 (+0.0369) | 0.2396→0.2642 (+0.0246) | 0.0010→0.0010 | ほぼ ±0.0000〜±0.001 ms で不変 | 66.4→146.8 |
| bench_1k | 0.7227→0.9457 / 1.1653→1.2820 | 0.5786→0.7987 (+0.2202) | 0.0655→0.2263 (+0.1608) | 0.3482→0.4055 (+0.0573) | 0.0061→0.0072 (+0.0010) | bloom +0.0010、他は ±0.0010 以内 | 104→188 |
| bench_5k | 1.3828→2.2014 / 1.5497→2.4404 | 1.2288→2.0634 (+0.8346) | 0.2386→0.9810 (+0.7424) | 0.8120→0.9011 (+0.0891) | 0.0123→0.0133 (+0.0010) | resolve +0.0010、tonemap -0.0010、fxaa -0.0010 | 221→305 |

  増えた GPU 時間の主因は **影パス**（カスケード 4 枚の描画・各カスケードのカリングで shadow が collector +0.037 / 1k +0.161 / 5k +0.742 ms）と、**不透明パス**（`PSMain` の比較サンプラ PCF 3×3 と境目ブレンドの追加サンプリングで opaque が +0.025 / +0.057 / +0.089 ms）です。ポスト以降のパス（resolve / bloom / tonemap / fxaa / hud）はほぼ変化ありません。CPU 記録側はカスケードごとの投射体収集・インスタンス充填で cpuWorkMs p50 が collector 0.1187→0.1343、bench_1k 0.2089→0.3468、bench_5k 0.7064→1.6672 ms に増えますが、画面の描画命令数は影の 4 カスケード分（collector +80.4、1k +84、5k +84 本）増加します。
  - **画質プリセットの確認**: low/medium/high/ultra の collector watch 90 画像の high との image-diff は low 2.7515（7.090%、50% 内部解像度・FXAA OFF・MSAA1 を含む）、medium 1.4322（3.674%、75%・MSAA1 を含む）、ultra 0.0124（0 px、4096² 影）。負例・異常系は追加していませんが、`--quality` に不正値を渡す既存検証は従来どおりです。
- **制限・未確認**: カスケードは最大 4 枚固定（もっと増やす設定はなし）、ローカルライトの影は未対応のまま、`ultra` の 4096² × 4 枚（約 256 MB）は RTX 4060 Ti でのみ確認、他 GPU 実機は未確認。遠カスケードは広範囲を覆うため近景よりテクセルが粗くなります。Studio の GUI 操作・保存（画質プリセットは play のみ反映、プレビューは従来どおり high 相当）と、`watch` の 90 フレーム以外の長時間画質検証は未確認です。

### 環境光と遮蔽：深度プリパス・SSAO・HDR 環境マップ（Sprint 29）

- **構成**: 不透明ジオメトリを描く前に **1 サンプル深度の深度プリパス**（`depthLinear_`: `R32_TYPELESS` / DSV `D32_FLOAT` / SRV `R32_FLOAT`、DSV ヒープ slot 5）を実行し、その深度から**ハーフ解像度の SSAO**（`aoTarget_`: `R8_UNORM`、RTV ヒープ slot 9）を計算します。Sprint 34 で SSAO の直後に**深度対応の分離ぼかし 2 パス**（横: `aoTarget_` → `aoBlurTarget_`、縦: `aoBlurTarget_` → `aoTarget_`、`aoBlurTarget_` は R8_UNORM・RTV ヒープ slot 10）を追加しました。MSAA 有効時のメイン深度 `depth_`（4x、`TEXTURE2DMS`）は SRV として読めないため、SSAO 用には常に 1 サンプルの `depthLinear_` を作って使います。メイン 3D パスの MSAA 深度・深度クリア・描画は従来どおりです。プリパスはメイン不透明パスと同じカメラカリング済みの不透明グループ（手続きメッシュ・glTF・失敗モデルのフォールバック立方体）を 1 サンプル深度へ描きます。半透明メッシュ・加算パーティクル・空は深度プリパスに含めません。
- **SSAO（`SsaoPSMain`）と深度対応ぼかし（Sprint 34 `AoBlurHPSMain` / `AoBlurVPSMain`）**: フルスクリーン三角形（`PostVSMain`）で、`depthLinear_` を `Load` し、`gInvViewProj` でワールド位置を復元、隣接深度から法線（深度不連続では近い側の隣接ピクセルを使用）を求めます。法線周りの半球から 16 サンプル（コサイン分布・距離減衰・ノイズで回転）を射影し、単一サンプル深度と比較して遮蔽率を計算します。パラメータは `render.ao`（0..1、既定 **0.6**、0 で無効）、`render.aoRadius`（0.05..4、既定 **0.8**、ワールド単位）、固定バイアス 0.035 m。ぼかしは 5 タップのガウス重み [0.06136, 0.24477, 0.38774, 0.24477, 0.06136] を横・縦に適用し、各タップは中心とのビュー深度差が相対 3%（最小 0.05 ワールド単位）を超えると滑らかに重み 0 になる深度対応 bilateral（物体の境目をまたがない）。メインの `PSMain` は最終 `aoTarget_` をハーフ解像度の 2×2 バイリニア＋深度重みで拡大し（`sampleAoUpscaled`、一致タップが無いシルエット画素は最も深度が近いタップへフォールバック）、境目に暗い/明るい縁を出しません。
- **遮蔽の適用範囲**: SSAO は**環境光（レガシー IBL の半球アンビエント＋環境反射）または HDR 環境マップ IBL の拡散・スペキュラ**にだけ乗算します。太陽光・ローカルライトの直接光と発光（`emissive` / 加算パーティクル）には掛かりません。ORM テクスチャの AO（R チャネル）とも乗算で合成します。**半透明メッシュ・加算パーティクルは AO 対象外**です（インスタンスデータ `extra.y`、レガシー描画では b2 の `gExtra.z` を `aoEnable` として渡し、透明は 0）。既定値は控えめで、物体周囲の黒い縁・全体の暗転・金属の真っ黒/真っ白化は確認していません。
- **HDR 環境マップ IBL（素材なし・実行時生成）**: `render.environmentMap` が true のシーンだけで使います（既定 false。指定しないシーンは従来の手続き IBL のままで、同じ出力になります）。素材ファイルは追加せず、`fogColor`（空の地平線色）・`ambient`・`sunDir`（太陽の向き）・`sunColor`/`sunIntensity`（太陽の色と強さ）から CPU でプログラム生成します:
  - 可視空と同じグラデーション（地平線→天頂、太陽グロー）に、環境光の底上げと太陽色のグローを加えた放射輝度。
  - **スペキュラ用キューブ** 64²・5 ミップ（ミップ 1..4 は GGX 重要度サンプリング 32 本でラフネス別にプリフィルタ）、**拡散照射キューブ** 16²（コサイン重み半球 64 サンプル）、**BRDF LUT** 64² RG（split-sum、64 サンプル、シェーダと同じ Schlick-GGX 幾何項）。すべて `R16G16B16A16_FLOAT` でアップロードします。
  - **作り直し条件**: 空・太陽設定（`fogColor` / `ambient` / `sunDir` / `sunColor` / `sunIntensity`）のハッシュが変わったときだけ CPU 生成し、フレームスロットごとのキューブ記述子へアップロードします（スロットごとに 1 回、古いリソースは `retiredEnv_` としてフェンス完了後に解放）。設定が変わらない連続フレームでは再生成しません（bench レポートの `environmentBuilds` / `environmentUploads` / `environmentBuildMs`: collector で build 1 回・upload 4 回・build 約 26.4 ms、環境マップ無効の bench_1k/5k で build 0 回）。
  - **シェーダ**: `gIrradianceMap`（t8）で拡散照射、`gEnvMap`（t7、LOD = roughness × 4）＋ `gBrdfLut`（t9）で `prefiltered * (F0 * brdf.x + brdf.y)` のスペキュラを計算。`render.environmentIntensity`（0..4、既定 1）で拡散・スペキュラ両方をスケールします。AO はここでも乗算され、直接光・発光には掛かりません。
- **シーン JSON / 画質プリセット / Studio**:
  - `render.ao`（0..1、既定 0.6、0 で SSAO なし）、`render.aoRadius`（0.05..4、既定 0.8）、`render.environmentMap`（bool、既定 false）、`render.environmentIntensity`（0..4、既定 1）。既定値と異なる場合のみ `saveScene` が出力し、ロード時と `validate` で範囲・型を検査します。`collector.json` は `ao:0.6, aoRadius:0.8, environmentMap:true, environmentIntensity:1.0` を設定しています。
  - 画質プリセット（`QualityProfile::ao` / `environmentMap`）: `low` は常に AO なし・環境マップなし、`medium`/`high`/`ultra` はシーン設定に従います（環境マップはシーンが指定したときだけ動作）。README のプリセット表も更新しました。
  - Studio インスペクターの「レンダー設定」→「環境光と遮蔽 (Sprint 29)」に `ao` / `aoRadius` スライダー、`environmentMap` チェックボックス、`environmentIntensity` スライダーを追加しました（AlwaysClamp、変更は既存の `applySceneEdit` → 保存経路）。
- **Frame 定数 / ルートシグネチャ / デスクリプタ**:
  - `kFrameCbFloats` を 256 → **320 float（1280 バイト × 4 スロット）**に拡張（Sprint 28 の 256 float の後ろに `invViewProj` 16 float、`screenParams`（xy=1/内部解像度、zw=内部解像度）、`aoParams`（強度・半径・バイアス）、`envParams`（有効・強度）、36 float のパディングを追加。`static_assert(sizeof(FrameConstants) == kFrameCbFloats*sizeof(float))` と 256 バイト境界の検査は維持）。
  - ルートシグネチャ **v7（50 DWORD ≤ 64）**: param12 に連続 6 記述子のテーブル `t7..t12`（環境キューブ / 照射キューブ / BRDF LUT / 深度 / AO / AO ぼかし中間）を追加し、静的サンプラ `s2`（リニア・クランプ）を追加。Sprint 29 時点は 5 記述子 `t7..t11` でしたが、Sprint 34 で `aoBlurTarget_` 用の `t12` を追加しました（NumDescriptors の増加はルート DWORD 数を増やしません）。D3D12 は同時に 1 つの CBV_SRV_UAV ヒープしかバインドできないため、このテーブルは専用ヒープではなく `srvHeap_` の予約インデックス 4..27（フレームスロットごとに 6 個 × 4 スロット）に置き、動的テクスチャは 28（`kDynamicSrvStart`）から割り当てています。既存の `srvHeap_` インデックス 0..3（影・白・フラット法線・中立 ORM）は不変です。
  - 新 PSO: `depthPrepassPso_`（`DepthVSMain`、DSV `D32_FLOAT`、RT なし・1x）、`ssaoPso_`（`PostVSMain` + `SsaoPSMain`）、`aoBlurHPso_` / `aoBlurVPso_`（`PostVSMain` + `AoBlurHPSMain` / `AoBlurVPSMain`、いずれも R8_UNORM・RT なし 1 枚・1x。Sprint 34 追加）。RTV ヒープは 11 個（slot 9 = SSAO、slot 10 = AO ぼかし中間）。GPU タイムスタンプは **22 個（11 パス × 2）**のまま（AO ぼかし 2 パスは `ao` 時間に含まれます）。bench レポートの `gpuMs` に `depth` / `ao` があり、`total` は 11 パスの合計。bench レポートには `aoStrength` / `aoRadius` / `environmentMap` / `environmentIntensity` / `environmentBuilds` / `environmentUploads` / `environmentBuildMs` も追加、`[quality]` ログに `ao=scene|off env=scene|off` を追加しました。
- **検証（実行済み・2026-12-25）**:
  - `tools\build.bat` OK / `tools\playtest.bat` ALL OK（greedy PASS 9/9・628 frames・`stateHash=f3dd4c07d56f5920`、決定論一致、idle FAIL）/ `validate --scene scenes\collector.json --strict` PASS（entities=26, errors=0, warnings=0）/ `tools\portability_check.bat` OK（80 files）。
  - `--gpu-debug` 付き: `watch --bot greedy --frames 700` exit 0・PASS 9/9・hash 同一・stderr 空（GPU エラー 0）、`--frames 90` はプレイテスト不合格メッセージのみで stderr 空。**内部解像度 50%**（`--internal-res 50` → internal 640×360）と **75%**（960×540）の watch 90 はどちらも GPU エラー 0。**MSAA なし**の `--quality medium`（internal 75%・msaa=1・shadow 3 カスケード）の watch 700 は PASS 9/9・hash 同一・GPU エラー 0、`--quality low`（internal 50%・msaa=1・AO OFF・環境マップ OFF・FXAA/ブルーム OFF）の watch 90 も GPU エラー 0。`watch --bot greedy --frames 700 --window-stress 120 --gpu-debug` は 120 回リサイズ＋最小化復帰 2 回＋フルスクリーン切替 4 回を実行し、exit 0・PASS 9/9・hash 同一・stderr 空、全 `[resize]` 行で `resolutionResources=13`（creates-releases=13）。WARP の `bench --scene scenes\collector.json --frames 10 --warmup 0 --warp --gpu-debug` は exit 0・`gpuErrors=0`（`msaaSamples=4`、`environmentBuilds=1`）。`play --gpu-debug` 4 秒・`AIEngineStudio.exe --gpu-debug` 6 秒は生存し stderr 空。
  - 負例: `render.ao=1.5` / `aoRadius=0.01` / `environmentIntensity=5` / `environmentMap="yes"` はそれぞれロードエラーで exit 1（`scene: 'render.ao' must be in 0..1` など）。
  - **変更前後画像**: `reports/compare/sprint29/`（git 対象外）に `before_<舞台>.png` / `after_<舞台>.png` と `diff_*.json` / `diff_*.png` を保存。before は Sprint 28 先端の exe、after は本変更の exe（同一シーン・同フレーム）。`metal`（金属球 5 種の roughness 違い + 誘電体球 + 半透明ガラス）meanAbsDiff=2.0378 / 2.596%（23921 px、差分は球の反射）、`corners`（壁・床・木箱の角 + 金属球）4.2945 / 4.593%（42326 px）、`shadow`（高い箱の影の中の箱・球・金属球）2.2783 / 6.339%（58416 px）、`collector`（watch 90）1.1521 / 0.955%（8802 px）、`bench_1k` 0.1312 / 0.014%（133 px、主に AO の接触部）。平均輝度・彩度は metal 38.10→39.00 / 0.499→0.503、corners 59.07→62.77 / 0.432→0.429、shadow 36.68→38.29 / 0.476→0.479、collector 27.94→27.72 / 0.449→0.470 で、暗転・白飛び・脱色はありません。`corners` で環境マップ OFF との差は meanAbsDiff=4.3284（43379 px）で環境マップの寄与、AO のみ OFF との差は 0.0526（0 px、最大 14/255）と控えめ。環境光主体の検証シーン（太陽 0.2・ambient 0.85・AO 1.0・半径 2.0）では AO OFF との差が最大 42/255・3% のピクセルで 10/255 超となり、AO が角・接触部の環境光を減衰させることを確認しました。ガラス越し・半透明部に AO 由来の破綻は見られません。
  - **GPU 時間（1920×1080・Release・high・デバッグレイヤーなし・600 frames・warmup 120・before/after 交互 5 回の中央値）**: 各計測の直前に `nvidia-smi` で他プロセスを確認し、計測直後（自プロセス終了から 1.5 秒待ってサンプル窓が落ち着いた後）にも取得。全 30 回で GPU 使用率 0〜2%・VRAM 2005 MiB・他に GPU を使うゲーム等なし、exit 0・`gpuErrors` 0・stderr 空。frame p50 の最大/最小は変更前 collector 1.014 / bench_1k 1.033 / bench_5k 1.003、変更後 1.017 / 1.009 / 1.009 ですべて ≤ 1.033 で安定。詳細は `reports/compare/sprint29/bench_summary.txt`。

| シーン | frameMs p50 / p95 (前→後) | gpuMs total p50 (前→後) | depth p50 | ao p50 | opaque p50 | transparent | resolve / bloom / tonemap / fxaa / hud | draws mean |
|---|---|---|---|---|---|---|---|---|
| collector (env あり) | 0.6048→0.7764 / 1.1482→1.1814 | 0.4669→0.6420 (+0.1751) | 0→0.0133 (+0.0133) | 0→0.1659 (+0.1659) | 0.2662→0.2601 (-0.0061) | 0.0010→0.0010 | ほぼ不変（fxaa -0.001） | 146.8→170.7 (+23.9) |
| bench_1k | 0.9665→1.2172 / 1.2696→1.3741 | 0.7997→1.0639 (+0.2642) | 0→0.0850 (+0.0850) | 0→0.1812 (+0.1812) | 0.4065→0.3994 (-0.0072) | 0.0072→0.0072 | resolve +0.001、他 ±0.000〜0.001 | 188→222 (+34) |
| bench_5k | 2.1961→2.7233 / 2.4148→2.9731 | 2.0613→2.5846 (+0.5233) | 0→0.2796 (+0.2796) | 0→0.2171 (+0.2171) | 0.9001→0.9236 (+0.0236) | 0.0133→0.0154 (+0.0020) | ほぼ不変 | 305→339 (+34) |

  - 増えた GPU 時間は **深度プリパス**（depth p50: collector +0.013 / 1k +0.085 / 5k +0.280 ms）と **SSAO**（ao p50: +0.166 / +0.181 / +0.217 ms、ハーフ解像度 16 サンプル）。不透明パスは環境マップありの collector/1k で IBL 計算が軽くなり微減、環境マップなしの bench_5k では AO テクスチャのサンプル分 +0.024 ms。半透明・後段パスはほぼ変化ありません。cpuWorkMs p50 は collector 0.1307→0.1452、bench_1k 0.3390→0.3760、bench_5k 1.6301→1.7062 ms（SSAO 用深度プリパスの記録・描画命令 +23.9〜+34 本）。
  - **性能目標**: 画質 `high`・1920×1080 の `bench_1k` は frameMs **p95 中央値 1.3741 ms ≤ 6.9 ms** で**合格**（5 回それぞれ 1.3741 / 1.3475 / 1.4094 / 1.4727 / 1.3420 ms）。collector は 1.1814 ms、bench_5k は 2.9731 ms で、これも従来の仮目標内です。
- **未確認・制限**: Studio の新規 AO / 環境マップ UI の実際のドラッグ操作と保存は未確認（起動と `--gpu-debug` での生存のみ）。RTX 4060 Ti 以外の実機は未確認（WARP は collector bench 10 frames の煙テストのみ）。SSAO はハーフ解像度のため細い遮蔽物では輪郭がややぼやけます。環境マップは 64² 立方体・5 ミップの控えめな解像度で、外部 HDR 素材の読み込み・鏡面反射のレイトレース（SSR）・TAA・自動露出は未対応です。ローカルライトの影は引き続き未対応です。

### スキンメッシュアニメーション（Sprint 32）

- **シーン JSON**: エンティティに任意の `"anim": { "clip": "<クリップ名>", "loop": true|false, "speed": <倍率>, "start": <秒> }` を追加（`EntityDef::anim/animClip/animLoop/animSpeed/animStart`）。`clip` は必須の非空文字列、`loop` は既定 true、`speed` は既定 1.0（-10..10）、`start` は既定 0.0。`saveScene` は `clip` を常に、`loop:false`・`speed != 1`・`start != 0` のときだけ残りを出力します。`validate` は値域に加えてモデルを読み込み、`anim.clip` が存在しなければエラー（例: `anim.clip 'Nope' not found in model (clips: 'Idle', 'Walk')`）、スキンが無いモデルなら警告、`model` が無ければ警告を出します。Studio インスペクターには「アニメーション (anim)」ヘッダ（有効化・clip・loop・speed・start）を追加しました。
- **glTF ローダ（`gltf_loader.h/.cpp`）**: プリミティブごとに `JOINTS_0` / `WEIGHTS_0` を u8/u16/f32 から読み、重みを正規化して `GltfPrimitive::skin`（4 影響）に保持。`nodes`（親インデックス・名前・基本 TRS。行列ノードは分解）、`skins`（ジョイントのノード番号・逆バインド行列。列優先 16 float をそのまま行ベクトル規約として保持）、`animations`（名前・長さ・ translation/rotation/scale チャンネル、LINEAR/STEP、範囲外は端のキーを保持）を読み込みます。CUBICSPLINE と morph weights チャンネルはスキップします。スキン付きメッシュノードは glTF 仕様どおりノード変換を無視してスキンで変形します（静的モデルは従来どおり `cgltf_node_transform_world` の行列）。
- **シミュレーション / 決定論**: `DrawItem` に `anim` / `animClip` / `animClock`（Sprint 34 以降は描画用時刻 `renderTime` を使い `animStart + (renderTime - 切替時刻) * animSpeed`。`renderTime` は直前ステップ `prevTime` と現在 `time` を `alpha` で補間し、`alpha = 1` では `time` と完全に同じ）/ `animLoop` を追加し、`Game::buildDrawList` が算出します（乱数・実時間なし）。`reset()` で `time=0` に戻れば再生も先頭に戻り、ポーズ中は `time` が止まるためポーズし、`saveStateJson` の `time` を `loadStateJson` で復元すれば同じクリップ位置から再開します。ループはクリップ長で剰余、非ループは `[0, 長さ]` にクランプします。
- **描画（CPU スキニング）**: `SceneGpu::record` がスキン付きモデルごとに基本 TRS ＋ クリップ（なければバインドポーズ）からジョイント行列（`inverseBind * jointWorld`、行ベクトル規約）を計算し、CPU で頂点位置・法線を変形して、フレームスロットごとの永続マップ頂点バッファ（`skinnedVb_`、4 スロット。初期 1 MiB、足りなければ 2 倍ずつ最大 64 MiB まで自動拡張）へ書き込みます。影（全カスケード）・深度プリパス（SSAO 用）・メイン不透明パスでは、既存の `gInstanceMode == 0` レガシー経路（`b1` モデル行列 = エンティティ行列、`b2`/`b3` マテリアル定数、`DrawIndexedInstanced(..., 1)`）で描画するため、シェーダ・PSO・ルートシグネチャ・インスタンスバッファ・静的モデルの経路は変更していません。影・SSAO・HDR ポスト・MSAA はそのまま適用されます。スキン付きインスタンスはカリングしません（常に描画）。スキニング頂点が 1 フレーム 64 MiB を超えた分は警告付きでスキップします。スキン付きモデルに含まれる非スキンのパーツ（手のジョイントに付けた武器など）は、アニメーション後のノード行列に追従して描画します。頂点は `GltfVertex` 32 バイトのまま（ウェイトは CPU 側のみ）です。
- **未対応・制限**: ブレンドツリー・IK・モーフターゲット・ルートモーション・GPU スキニングは未対応。スキン付きモデルのカリングは常時可視、1 フレームのスキニング頂点は 64 MiB まで。スキンを 1 つも持たないモデルのノードアニメーションは再生しません。`CUBICSPLINE` チャンネルは無視します。`humanoid.glb`（15 ジョイント・8 プリミティブ・1044 三角形・`Idle` 2.0s / `Walk` 1.0s）で確認済みです。
- **検証（実行済み）**: 一時シーン（`scenes/collector.json` 派生、`%TEMP%` に保存・コミットなし）に `humanoid_walk`（`assets/models/humanoid.glb`, `anim: {clip:"Walk", loop:true}`）を置き、`watch --bot idle --frames 70 --shot-every 10` で撮影。キャラクターがライト・影付きで表示され、フレーム間で歩行ポーズが変化（`image-diff` で差分 bbox がキャラクター領域 `[713,281,780,433]` のみ）、ループ 1 周期後のフレーム 10 と最終フレーム 70 は差分 0 px、`Idle` は小さな上半身の動きのみ、`anim` 無しはバインドポーズ、`speed:2` のフレーム 10 と `speed:1` のフレーム 20 は差分 0 px、`start:0.25` のフレーム 5 と `start:0` のフレーム 20 は差分 0 px、同一実行 2 回のフレーム 20 は差分 0 px、`--save-state`（フレーム 30）→ `--load-save` 再開の最終フレーム 70 は無中断実行と差分 0 px を確認しました。

### アニメーション切替・クロスフェード（Sprint 33）

- **フローイベント `action: "anim"`**: `"flow": { "events": [ { "when": "time:1.0", "action": "anim", "target": "humanoid_walk", "clip": "Walk" } ] }` のように指定します（`when` は既存の条件すべてに対応）。`clip` は `action: "anim"` のとき必須の非空文字列で、他の action に付けるとロードエラー。`target` は `"anim"` ブロックと `model` を持つエンティティである必要があります。`loadScene` は `clip` の型・空文字・`anim` 以外への指定・`anim` での欠落をエラーにし、`validate` はさらにターゲットのモデルを読み込み、存在しないクリップを利用可能一覧付きでエラー（例: `anim target 'humanoid_walk' clip 'Nope' not found in model (clips: 'Idle', 'Walk')`）、`anim` ブロックやモデルが無いターゲットもエラーにします。
- **実行時の切替**: `Game::updateFlowEvents` が `action: "anim"` を処理すると、対象エンティティのランタイムクリップ `Entity::animClip` を `clip` に切り替えます。同じクリップなら何もしません（再トリガーで先頭に戻らない）。新クリップの時刻は切替時刻を起点に `anim.start + (time - 切替時刻) * anim.speed` で進みます（ループ・速度はシーン定義の設定を使用）。`reset()` でシーン定義の `clip`・先頭時刻に戻ります。
- **クロスフェード**: エンティティの `"anim"` に任意の `"fade": <秒>`（0..10、既定 0 = 即時切替）を追加（`EntityDef::animFade`、`kAnimFadeMax = 10`）。`fade > 0` のとき、切替前のクリップ（旧クリップは自前の時刻で進行を継続）と新クリップを `fade` 秒かけてクロスフェードします。`DrawItem` に `animOutgoing`（フェードアウト中のクリップ。古い順）と `animBlend`（新クリップの重み 0..1）を追加し、`SceneGpu` が各クリップのローカル TRS ポーズを評価して、ノードごとに移動・スケールは線形補間、回転は slerp で合成してからジョイント行列・CPU スキニングを行います。シェーダ・PSO・ルートシグネチャは変更なし。フェード終了で旧クリップ状態を破棄しますが、描画は `prevTime..time` の補間時刻を使うため、`prevTime >= fadeStart + fadeDur` になってから（補間時刻がフェード末を過ぎてから）破棄します。フェード途中に再び切り替えた場合は、それまでのクリップも残して重ね（最大 `kAnimOutgoingMax = 8`、超えたら最古を破棄）、画面に見えているポーズから続けて混ぜるため、姿勢が飛びません。
- **決定論とセーブ**: `anim.fade` は `saveScene` が 0 以外のときだけ保存し、`loadScene` と `validate` が範囲・型を検査します。`saveStateJson` は既定から変化したアニメ状態を `animOverrides: [{ id, clip, switch, prevClip?, prevSwitch?, fadeStart?, fadeDur?, olderFades? }]`（`olderFades` は重なったフェードの古いクリップ）として保存し、`loadStateJson` は `animOverrides` 未包含の旧セーブも互換のまま復元します。これによりフェード途中・切替後のどちらでセーブ／再開しても、無中断実行と同一の `Game::time`・フェード重み・ポーズになります。`stateHash` への影響はありません。
- **Studio**: 「アニメーション (anim)」インスペクターに「クロスフェード (fade 秒)」ドラッグ（0..10、`AlwaysClamp`）を追加しました。フローイベント自体のエディタは未追加で、JSON を直接編集します。
- **検証（実行済み）**: `humanoid.glb` の一時シーン（`anim: {clip:"Idle", loop:true, fade:0.25}` ＋ `time:1.0` で `action:"anim"`→`Walk`）を `watch --bot idle --frames 92 --shot-every 1` で撮影。フレーム 60 までは Idle 参照と 0 px、フレーム 61（切替ステップ、重み 0）は Idle 参照と 0 px、フレーム 67（中間）は Idle 参照と mean 0.0476 / 1138 px・Walk 相当（フレーム 6）と mean 0.0621 / 1608 px のどちらとも異なる中間ポーズ、フレーム 76 以降は Walk 参照（対応位相）と 0 px で一致しました。`fade: 0` ではフレーム 61 から即座に Walk（対応位相と 0 px）。`trigger:<id>:enter` 版でもフレーム 1 で切替・フレーム 16 以降 Walk 参照と 0 px。フレーム 67 で `--save-state` → `--load-save` 再開したフレーム 68 / 70 / 90 は無中断実行とそれぞれ 0 px、フレーム 90 で保存 → 120 まで再開も 0 px、`animOverrides` を除いた旧形式セーブは Idle に戻り Idle 参照と 0 px。負例（存在しない clip、`clip` 欠落、`clip` 空文字、`activate` への `clip`、`anim`/モデル無しターゲット、`fade` 範囲外・型違い）はすべてエラーで exit 1。build / `tools\playtest.bat` ALL OK（hash `f3dd4c07d56f5920`・628 フレーム）/ `validate --scene scenes\collector.json --strict` PASS / portability OK。

### 品質修正：影の extent・SSAO ぼかし・アニメーション描画時刻（Sprint 34）

Sprint 28〜33 で入った見た目の不具合 3 点を、新しい機能を足さずに直しました（schemas・CLI・セーブ形式・`stateHash` は不変）。

- **カスケード影の extent（`scene_gpu.cpp`）**: カスケードごとの正方形オルソ範囲を、視錐台スライス 8 隅のライト空間 AABB から求めるのをやめ、**視錐台スライスの外接球**（中心はカメラ前進軸上で `min(0.5*(sliceNear+sliceFar)*(1+scaleSq), sliceFar)`、半径は `sqrt(max(sliceNear^2*scaleSq + (sliceNear-center)^2, sliceFar^2*scaleSq + (sliceFar-center)^2))`、fov/aspect と sliceNear/sliceFar だけの関数）から `extent = 2 * 半径` を求め、`kShadowExtentQuantum = 1/16` に切り上げるようにしました。カメラの向きでテクセルサイズが変わる問題（AABB では最大約 1.39 倍、テクセルスナップが効かず影の縁が揺れる）を解消し、中心は外接球中心のライト空間 XY をテクセル単位でスナップ、奥行きは外接球 Z 範囲 ± 半径から従来マージンを足して決めます。
- **SSAO のぼかしと拡大（`scene_gpu.*`, `basic.hlsl`）**: ハーフ解像度 `aoTarget_` に書いた 16 サンプル SSAO に、**深度対応の 5 タップ分離ぼかし（横→縦の 2 パス）**を追加しました（横は `aoTarget_` → 新設 `aoBlurTarget_`、縦は `aoBlurTarget_` → `aoTarget_`）。各タップは中心とのビュー深度差が相対 3%（最小 0.05）を超えると滑らかに重み 0 になる bilateral で、物体の境目をまたぎません。メイン `PSMain` は `sampleAoUpscaled()` で 2×2 バイリニア＋深度重みの**深度対応アップスケール**を行い、一致するタップが無いシルエット画素は最も深度の近いタップにフォールバックします。ルートシグネチャ param12 のテーブルを `t7..t11` から `t7..t12`（スロットごと 6 記述子、`aoBlurTarget_` の SRV は `t12`）に拡張し、`srvHeap_` 予約は 4..27、`kDynamicSrvStart=28`、RTV ヒープは slot10 追加で 11 個、`aoBlurTarget_` は解像度依存リソースとしてリサイズ時に再作成します（`liveResolutionResources()` は msaa4 で 14、msaa1 で 13）。PSO は `aoBlurHPso_` / `aoBlurVPso_` を追加（AO パスは SSAO 1 + ぼかし 2 の 3 描画、`ao` 時間に含む）。
- **アニメーションの描画時刻（`game.h/.cpp`）**: `Game` に保存・ハッシュ対象外の `prevTime`（`step()` 冒頭で前ステップ時刻を退避、`reset()` / `loadStateJson()` の `snapInterpolation()` で `prevTime = time`）を追加し、`buildDrawList(out, alpha)` は `renderTime = (alpha >= 1) ? time : prevTime + (time - prevTime) * alpha` を使うようにしました。`animClock`、`animOutgoing` 各層の `clock`、`animBlend = (renderTime - fadeStart) / fadeDur` はすべて `renderTime` 基準です。切替直後など `renderTime < switchTime` になる場合は経過時間を `max(0, ...)` にクランプし、負の時刻やループ端（切り替え前の動き）が混ざらないようにしました。`alpha = 1` では `time` をそのまま使うので、従来の watch / Studio / bench の結果は完全に同一です。フェード終了の破棄判定は `prevTime >= fadeStart + fadeDur` で行い、補間レンダリングの最後の 1 ステップが飛ばないようにしました（`alpha=1` 画像・セーブ再開・`stateHash` は不変）。`saveStateJson` / `loadStateJson` の形式は変えていません。
- **検証（実行済み・2026-12-27）**:
  - `tools\build.bat` OK / `tools\playtest.bat` ALL OK（greedy PASS 9/9・628 frames・`stateHash=f3dd4c07d56f5920`、決定論一致、idle FAIL）/ `validate --scene scenes\collector.json --strict` PASS / `tools\portability_check.bat` OK（80 files）。`--gpu-debug` 付き `watch --bot greedy --frames 700` exit 0・PASS・stderr 空（GPU エラー 0）、`watch --frames 90` は不合格メッセージのみで stderr 空、WARP `bench --scene scenes\collector.json --frames 10 --warmup 0 --warp --gpu-debug` exit 0・`gpuErrors=0`・`resolutionResources=14`。`watch --bot greedy --frames 700 --window-stress 120 --gpu-debug` は exit 0・stderr 空で 122 回の `[resize]` すべて `resolutionResources=14`（最終 creates=1722・releases=1708、差 14）。`play --gpu-debug` 4 秒・`AIEngineStudio.exe --gpu-debug` 6 秒生存・stderr 空。`--quality low` / `medium` の `--gpu-debug` watch も GPU エラー 0。
  - **影**: 1 人称カメラ（pitch 35°・fov 50°）を 1 フレーム 0.2° ずつ回す連続 60 フレーム（1280×720、sun [0.5,1.0,0.42]、fxaa/bloom/AO OFF）で計測。texel サイズは変更前 cascade0 0.0193332〜0.0202384・cascade1 0.0406502〜0.0425535・cascade2 0.0766142〜0.0802014・cascade3 0.216144〜0.226264（全カスケード 60 フレームすべて別値、比 1.04682）→ 変更後 cascade0 0.0208130・cascade1 0.0463562・cascade2 0.0899048・cascade3 0.241150（60 フレームすべて 1 値のみ、比 1.000000）。床に固定した影の縁（画面 y=380 のサブピクセル境界）は 5 次フィット残差 RMS 1.340px・最大 2.443px／2 階差分 RMS 2.430px → 0.0354px・0.0776px／0.1059px に減少。画像・解析は `reports/compare/sprint34/before_shadow_rotate/` / `after_shadow_rotate/` / `shadow_measure.json` / `analyze_shadow.py`。
  - **SSAO**: 平らな床・壁と箱・球・浮いた箱を置いた一時シーン（ambient のみ・sun 0・AO 1.0・半径 1.0、AO ON/OFF の 2 枚から逆トーンマップで AO を復元）で計測。壁面の水平帯（y365..367, x560..719）の AO 標準偏差 0.01829→0.00888（2.06 倍減）、床面の水平帯（y374..376, x560..719）0.02410→0.00826（2.92 倍減）、局所ばらつき（5×5 平均との差の std）は壁下部領域 0.00465→0.00166・床の箱近傍 0.00767→0.00218。浮いた箱のシルエット外側 1〜3px の壁リング 2565 画素は変更前後とも AO 平均 1.0000・最小 1.0000（暗い縁なし、明るい縁もなし）。拡大画像（3× nearest）`halo_float_box_{before,after}_zoom.png` / `halo_sphere_*_zoom.png` / `halo_box_*_zoom.png` を目視確認し、変更前の球周囲・壁床境界のざらつきが変更後は滑らかで輪郭外への色漏れがないことを確認。画像・解析は `reports/compare/sprint34/{before,after}_ssao_{on,off}/`・`ssao_measure.json`・`analyze_ssao.py`。
  - **アニメーション**: `humanoid.glb` の Walk を frame 31（prev=0.500000179, time=0.516666830）で評価し、スキニング後 2104 頂点を alpha 0 / 0.25 / 0.5 / 0.75 / 1 でダンプ（一時計測用の計装、コミット前に除去）。隣接 alpha 間の頂点 RMS は 0.00108672 / 0.00108774 / 0.00108876 / 0.00108979（ほぼ均等、最大/最小 1.003）、alpha 0→1 ベクトルへの射影係数は 0.000000 / 0.249644 / 0.499529 / 0.749651 / 1.000000。alpha=1 の描画は修正前 exe および `origin/main` exe と隔離シーン（太陽 0・AO 0・FXAA/bloom OFF）で image-diff 0 px。切替直前・直後（fade 0.25 と 0）のログでは全 clock / blend が 0 以上で、切替フレームの新クリップ時刻は 0 にクランプ、fade 0 では旧クリップが残らないことを確認。リセット直後（frame 1, alpha 0.25: clock 0.004166667）・セーブ/ロード直後（frame 32, prev=0.516666830 から clock 0.0208333, blend 0.08333）も負値なし。数値は `reports/compare/sprint34/anim_measure.json` / `analyze_anim.py`。
  - **変更前後画像**: `reports/compare/sprint34/`（git 対象外）に、collector（watch 90）/ bench_1k / bench_5k（watch 30）の `before_*` / `after_*` / `diff_*.json/png`、影回転テストの 60 枚、SSAO テスト（ON/OFF と拡大 PNG）、アニメーション隔離シーンの `anim_before_iso` / `anim_after_iso` を保存しました。`origin/main` の exe とも比較し、collector / bench_1k / bench_5k の `before_*` は `origin/main` と image-diff 0 px（`diff_origin_to_before_*.json`）、`origin/main` → 変更後は collector meanAbsDiff 0.0052 / 0 px、bench_1k 0.2053 / 533 px、bench_5k 0.2608 / 842 px（すべて threshold 2.5 未満の小さな AO/影の差）。
  - **ベンチ（参考・保留）**: 1920×1080・Release・high・デバッグなし・600 frames・warmup 120・collector greedy / bench_1k・bench_5k idle を変更前後で交互 5 回（計 30 回、全回 exit 0・`gpuErrors=0`・stderr 空、`resolutionResources` 変更前 13 → 変更後 14、draws mean collector 170.7→173.2 / 1k 222→224 / 5k 339→341）計測しました。ただし計測中は `TFTClient-Win64-Shipping.exe`（+ `Riot Client.exe`）が GPU を使用し続け（30 回すべての前後スナップショットで使用中、待機 5 分×最大 30 分でも空かず）、指示どおり終了させなかったため、**この測定は「保留（GPU 使用中のプロセス名: TFTClient-Win64-Shipping.exe / Riot Client.exe）」であり、性能の合否は未確認**です。参考値（中央値、変更前→変更後）: frameMs p50/p95 は collector 1.3039→1.4355 / 3.7234→3.7940、bench_1k 1.9202→2.0615 / 4.1569→4.3932、bench_5k 4.0638→4.2310 / 6.3503→6.4794 ms。gpuMs total p50 は collector 1.1008→1.2329（+0.1321）、1k 1.6804→1.8171（+0.1367）、5k 3.6951→3.8200（+0.1249）。パス別 p50（変更前→変更後、collector / 1k / 5k）: ao 0.2703→0.3369 / 0.2703→0.3031 / 0.2581→0.3041（+0.0666 / +0.0328 / +0.0461、横縦 2 パス分）、opaque 0.4383→0.5238 / 0.5929→0.6984 / 1.2196→1.4597（+0.0855 / +0.1055 / +0.2401、深度対応アップスケールのタップ増）、shadow 0.0891→0.0860 / 0.3901→0.3538 / 1.3793→1.2370、その他パスはほぼ不変。`bench_1k` の frameMs p95 は参考値 4.39ms（≤6.9ms）ですが、GPU 使用中の測定のため**合格とは判定しません（未確認）**。詳細は `reports/compare/sprint34/bench_summary.json` と `bench_runs.json`。
- **未確認・制限**: Studio の GUI 操作（AO/影/アニメ欄の編集）は起動・生存と `--gpu-debug` エラー 0 のみ確認（自動操作は未実施）。RTX 4060 Ti 以外の実機は未確認（WARP は bench 10 frames の煙テストのみ）。GPU が空いた状態での性能再計測は未実施（`TFTClient-Win64-Shipping.exe` 使用中）。SSAO はハーフ解像度のまま（ぼかし・アップスケールでなめらかにしたが、サブピクセルの細い遮蔽物は再現しない）。

### 多数のライト：StructuredBuffer・タイルカリング（Sprint 35）

- **StructuredBuffer 化 / Frame 定数**: `render.lights` を Frame 定数 CB の `lightPos/lightColor/lightDir/lightCone[8]` から `StructuredBuffer<LightData>`（`t13`、64 バイト/灯: posRange / colorIntensity / dirType / cone）へ移行しました。`FrameConstants` の上記 4 配列を削除し、`kFrameCbFloats` を 320 → **192 float（768 バイト/スロット、160 float 使用 + 32 padding、4 スロットリング、256 バイト境界維持）** に縮小、末尾に `lightParams[4]`（x=有効ライト数、y=タイル列数、z=タイル行数、w=タイル上限。0 はフォールバック）を追加しました。C++ `FrameConstants` と HLSL `cbuffer Frame` の並びを一致（`static_assert` 維持）。
- **上限**: `kMaxSceneLights=256`（Sprint 7 の 8 から拡張、128 灯以上対応）。`validate` は 256 灯超を error（描画は先頭 256 灯）、Studio の追加ボタン上限・「%d / %d 灯」・赤警告も同じ定数に追随します。`scenes/bench_lights.json` は 128 灯です。
- **タイルカリング**: 画面を **32×18（576 タイル）** に分割（NDC で固定、内部解像度 50/75/100% とリサイズでは `gScreenParams` の内部解像度に正規化してマッピング）。CPU の `SceneGpu::record` 冒頭で有効ライト（intensity>0, range>0）を圧縮して `t13` スロットへ書き込み、各タイルの 4 側面錐台（カメラ基底の view 空間で `x - tanX*nxL*z >= 0` 等）とライト球（range×1.001+0.01 の保守的半径）を判定します。タイルごとに `LightTileEntry{offset,count}`（`t14`）と `uint` インデックス列（`t15`）をフレームスロットの UPLOAD リングへ書きます。`PSMain` は `SV_Position` からタイルを求め、`gLightTiles[tile]` のリストだけを `evalLocalLight()` で評価します（不透明・半透明・CPU スキニング/glTF すべて共通の `PSMain`/`gLights` 経路）。
- **上限超過時の動作**: 1 タイルでも候補が `kMaxLightsPerTile=128` を超えたフレームは `lightParams.w=0` として全ピクセルが `gLights[0..activeLights)` を直接ループする**全ライト総当たりへフォールバック**します（最大 256 灯）。インデックス列は上限内に収めて書き込み、上限超過を理由にライトを落とさないため、区切り模様・取りこぼし・画面破綻を出さず、参照シェーダと同一画像になります。`bench` レポートの `lighting` で `activeLights/tileReferences/maxLightsInTile/overflowTiles/overflowCandidates/fallbackUsed` を確認できます。
- **ルートシグネチャ / SRV**: root signature を v8 としてコメント更新。param12 の連続テーブルを `t7..t12` の 6 本から **`t7..t15` の 9 本**へ拡張しました（`kExtraSrvPerSlot=9`、4 スロット × 9 = 予約 index 4..39、`kDynamicSrvStart=40`）。追加 SRV は `t13` ライト、`t14` タイル情報（8 バイト stride）、`t15` タイルインデックス（4 バイト stride）で、4 スロット連結の UPLOAD バッファを `Buffer.FirstElement` でスロット選択します。ルート DWORD コストは再計算して **50 DWORD ≤ 64** のまま（2 CBV + 16+12+4+4+4 root constants + 4+1+1 tables + 2 root SRV）。
- **検証（実行済み・2026-12-27）**:
  - `tools\build.bat` OK / `tools\playtest.bat` ALL OK（greedy PASS 9/9・628 frames・`stateHash=f3dd4c07d56f5920`）/ `validate --scene scenes\collector.json --strict` PASS / `validate --scene scenes\bench_lights.json --strict` PASS（entities=35, lights=128, errors=0, warnings=0）/ `tools\portability_check.bat` OK（81 files）。
  - `--gpu-debug` 付き `watch`（collector 90 / bench_lights 30 / overflow200 10）で GPU エラー 0。`play --gpu-debug` 4 秒生存・`[play] exit`、`AIEngineStudio.exe --gpu-debug` 6 秒生存・正常終了、いずれも stderr 空。WARP `bench --scene scenes\collector.json --frames 10 --warmup 0` exit 0・`gpuErrors=0`。
  - **既存 8 灯以下の不変**: 変更前（Sprint 34 先端 exe）と変更後の collector watch 90 / bench_1k watch 30 / bench_5k watch 30 はすべて image-diff **meanAbsDiff 0.0000 / 0 px**。features8（skinned humanoid + 透明ガラス + 8 灯）と dark8 は 100%・50%・75% の全条件で before vs after **0 px**。よって skinned / 半透明にも同じライトが当たり、内部解像度 50/75% でもずれません。
  - **タイルカリングの完全一致**: 全ライトをピクセルごとに直接評価する参照シェーダ（テスト用、`reports/compare/sprint35` のみ）と比較しました。40 灯の暗いシーン（`sprint35_lights40`）で 100%・50%・75% が **0 px**、`bench_lights`（128 灯）の tiled 結果も参照と **0 px**（`maxLightsInTile=68 <= 128`, `overflowTiles=0`）。`--window-stress 40`（320×180〜1920×1080、最小化2回、フルスクリーン4回）で撮った 23 PNG（1280×720 / 1920×1080 / 720×405 / 1600×900 等）も参照とすべて **0 px**（GPU エラー 0）で、リサイズ後もタイル / ライトがずれません。
  - **暗いシーン / カットオフ / 区切り模様**: `sprint35_dark8`（ambient 0.012・sun 0・8 灯）と `sprint35_lights40`（1280×720）の目視で、ライト範囲外への線状の切れ・32×18 の画面区切りに沿った四角い模様は見えず、滑らかな色池と暗部を確認しました。`bench_lights` の目視でも 128 灯の色池・金属球・glTF humanoid/robot・透明キューブが点灯し、区切り模様なし（参照と 0 px）です。
  - **上限超過**: 200 灯を 1 タイルに集中させた `sprint35_overflow200`（`validate --strict` PASS、200<=256）で `lighting.activeLights=200, maxLightsInTile=128, overflowTiles=218, overflowCandidates=11274, fallbackUsed=true`。`watch --gpu-debug` 10 frames は GPU エラー 0、参照シェーダ（全 200 灯）と **meanAbsDiff 0.0000 / 0 px**、`bench` smoke は exit 0・`gpuErrors=0`。フォールバックでも画面は壊れず、区切り模様なしです。
  - **負例**: `sprint35_lights257`（257 灯）は `validate --strict` が `render.lights has 257 entries (max 256; extra lights are ignored by the renderer)` で exit 1。
  - **変更前後画像**: `reports/compare/sprint35/`（git 対象外）に `before_*.png` / `after_*.png` / `diff_*.json/png`。collector・bench_1k・bench_5k は before=after 0 px、bench_lights は before meanLuma 9.11 → after 17.60（128 灯全灯が寄与、meanAbsDiff 9.8901 / 39.347%）、overflow200 は 6.05 → 26.56（200 灯全灯）。features8/dark8（100/50/75）は before=after 0 px、lights40 は 6.6231 / 32.095%（8→40 灯）。
- **ベンチ**: **保留・参考値**（2026-12-27 01:56〜02:27 に 5 分おき最大 30 分 `nvidia-smi` を確認しましたが、`TFTClient-Win64-Shipping.exe` / `LeagueClientUxRender.exe` / `League of Legends.exe`（+ `Riot Client.exe`）が GPU を使用し続けたため全 40 回の前後スナップショットで使用中・使用率 16〜98%・VRAM 約 3.3〜3.6 GiB、終了させない）。**測定は「保留（GPU 使用中のプロセス名: League of Legends.exe / LeagueClientUxRender.exe / Riot Client.exe）」であり、性能の合否は未確認**です。同じ条件（1920×1080・Release・high・デバッグなし・600 frames・warmup 120、collector greedy / bench_1k・bench_5k・bench_lights idle、before/after 交互 5 回 = 40 回、全回 exit 0・gpuErrors 0・stderr 空）の参考値（中央値、変更前→変更後）: frameMs p50/p95 は collector 1.0171→1.0392 / 1.8545→1.9087、bench_1k 1.7146→1.6776 / 2.5223→2.5228、bench_5k 3.7425→3.8154 / 4.9706→4.9891、bench_lights（before は旧実装で先頭 8 灯のみ、after は 128 灯）1.0282→1.9694 / 1.8102→2.7317 ms。gpuMs total p50 は collector 0.7583→0.7803、bench_1k 1.3169→1.2882、bench_5k 3.5287→3.5528、bench_lights 0.7455→1.6476 ms（bench_lights の opaque p50 0.3011→1.0854 ms は 128 灯評価の増加）。bench_1k の参考 p95 は 2.5228ms（≤6.9ms）ですが GPU 使用中のため**合格とは判定しません（未確認）**。bench_lights の `lighting` は activeLights=128 / tileRefs=20928 / maxLightsInTile=68 / maxLightsPerTile=128 / overflowTiles=0 / overflowCandidates=0 / fallbackUsed=false。描画命令数は collector 173.2・bench_1k 224・bench_5k 341・bench_lights 274 で変更前後同数。詳細は `reports/compare/sprint35/bench_summary.json` / `bench_runs_meta.json` / `nvidia_snapshots.txt`。
- **未確認・制限**: Studio のライト追加/削除/スライダー操作の GUI 自動操作は未実施（起動・`--gpu-debug` 生存のみ）。RTX 4060 Ti 以外の実機は未確認（WARP は collector 10 frames の煙テストのみ）。ローカルライトの影は未対応（従来どおり）。タイル上限超過フレームは総当たりになり負荷が上がります（正しさは維持、通常の 128 灯シーンは `maxLightsInTile=68` でキャップ内）。

### GPU スケルトンアニメーション：計算シェーダ変形・カリング・上限（Sprint 36）

- **GPU 変形（`basic.hlsl` / `scene_gpu.*`）**: スキン付きモデルの各スキン付きプリミティブを「パーツ（`SkinPiece`）」としてモデル読み込み時に 1 本のソース `StructuredBuffer<SkinSourceVertex>`（位置・法線・UV・4 関節・4 重み、64 B、JOINTS はパレット内の平坦化済み index）へ詰めます。`record()` で可視キャラクターごとに CPU でクリップを解決してノード TRS を評価し、`inverseBind * jointWorld` の骨行列をフレームスロット別の UPLOAD パレット（1 体あたり全スキンの関節数、64 B/行列）へ書き込み、キャラクターごとに `SkinCS`（64 スレッド/グループ）を 1 回だけ `Dispatch` します。変形結果はフレームスロット別の `StructuredBuffer<SkinVertex>`（32 B、最大 `kMaxSkinnedVerticesPerSlot=524288` 頂点/スロット）に書き、同じ結果を全影カスケード・深度プリパス（SSAO 入力）・メイン不透明パスの **GPU スキン用 PSO**（`psoSkin_` / `shadowSkinPso_` / `depthPrepassSkinPso_`、VS は `SkinVSMain` / `SkinShadowVSMain` / `SkinDepthVSMain`）で `t18` から読みます。インスタンス描画は 1 グループ 1 ドロー（`DrawIndexedInstanced`）のまま、キャラクターごとの出力ベースを `InstanceData.extra.z`、パーツ先頭を `b6.gDrawPad0` で渡します。通常の非スキン PSO の VS/PS とシェーダ経路は従来どおりです。
- **ルートシグネチャ / リソース**: グラフィックスのルートシグネチャは 13 パラメータ・50 DWORD のまま（v8）。param12 のテーブルを `t7..t15`（9 個）+ `t18`（変形結果 SRV）の **10 記述子/スロット**に拡張し（予約 SRV index 4..43、`kDynamicSrvStart=44`）、`record()` は GPU スキン描画のあるフレームでは影パスと深度プリパスでも `srvHeap_` と per-slot の param12（`t18` を含む）を明示的にバインドし、AO パスとメイン パスもそれぞれ param12 をバインドします（非スキンシーンの影・深度パスには追加しません）。点検で影・深度パスの param12 バインド漏れ（フレーム 1 の GPU スキン影が欠ける）を修正しました。コンピュート専用に小さなルートシグネチャ `skinRootSig_`（param0 = root SRV `t16` ソース、param1 = root UAV `u0` 出力、param2 = root SRV `t17` パレット、param3 = root 定数 `b8` 4 dword: 頂点/パレット数）を分離しました。変形バッファはスロットごとに `D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS` で作成し、状態を `skinOutState_[4]` で追跡（UAV → compute → `NON_PIXEL_SHADER_RESOURCE` → 次回スロット再利用時に UAV）してリークなく遷移します。
- **カリング（`--no-cull` 対応）**: キャラクター単位（`DrawItem` 1 体）で、モデル空間の保守的境界球（全クリップの全キー・バインド姿勢から各ノードの最大 |translation| / |scale| を取り、任意の回転・任意のフェード合成でも収まるよう階層伝播した上限。固定パーツ（インスタンス `skin < 0`）もノード境界で包含）をエンティティ行列で変換して判定します。カメラ視錐台（マージン 0.01）で不可視なら `culledView`、影は **カスケードごと**にライト側錐台（マージン 0.05）で判定して `culledShadow` に計上します。カメラにも全カスケードにも入らないキャラクターは姿勢評価・変形・GPU ディスパッチ・描画をすべてスキップします。影だけに映る（カメラ外）キャラクターは影の変形・描画だけを行います。`--no-cull` はカメラと全カスケードの判定を無効化し、ON/OFF 画像は完全一致（0 px）です。
- **上限とメッセージ**: 1 フレームスロットあたり **524,288 頂点**（`kMaxSkinnedVerticesPerSlot`）・**8,192 骨**（`kMaxSkinnedBonesPerSlot`）。超過したキャラクターは落ちずにスキップされ、`[SceneGpu] skinned vertex buffer full (cap 524288 vertices per frame slot); character skipped: <model>` / `[SceneGpu] skinned bone palette full (cap 8192 bones per frame slot); character skipped: <model>` を警告し、bench レポートの `skinning.skippedVertexCap` / `skippedBoneCap` に件数を出します。
- **CPU 経路（`--cpu-skin`）**: 従来の CPU 変形（`skinnedVb_` スロット別 UPLOAD バッファ + レガシー `gInstanceMode=0` 描画）を比較用に残しました。同じカリング・境界球・固定パーツ・クリップ／フェード処理を使います。CPU 経路は変更前（Sprint 35）の画像とほぼ一致し（bench_anim_1/10/50/100 全フレーム 0 px、固定パーツ付き test_anim_prop 79 フレームで最大 1 px・meanAbsDiff 8.1e-5）。GPU 経路は Sprint 36 点検で `SkinCS` の骨パレット転置読みを修正（`struct SkinBone { row_major float4x4 m; }` + `StructuredBuffer<SkinBone>`）。修正前の GPU vs CPU は `bench_anim_100` の比較 final で 6,872 px・最大差 196、修正後は全フレーム走査で最大差 24/87/94/94・差>30 画素は最大 0/4/4/4（孤立したシルエット輪郭 1 px のみ）、`test_anim_prop` 100 フレームは最大差 52・差>30 1 px。
- **ベンチ / 負荷シーン**: `tools\make_bench_scenes.ps1` に固定シードの `Make-AnimScene` を追加し、`scenes\bench_anim_1/10/50/100.json`（humanoid.glb を 1/10/50/100 体、1 体ずつ別の `anim.start`・speed・Idle/Walk で配置、既存 `bench_1k`/`bench_5k` は再生成で差分なし）を生成します。bench レポートに `skinning {mode, skinnedCharacters, gpuDispatches, vertexCap, boneCap, skippedVertexCap, skippedBoneCap, cpuPrepareMs, dispatchRecordMs}` を追加、コンソールにも `skin=gpu|cpu chars=N` を出力します。
- **変更前後の計測（1920×1080・Release・high・デバッグなし・600 frames・warmup 120・before/after 交互 5 回の中央値、全 70 回 exit 0・stderr 空・`gpuErrors=0`、`nvidia-smi` 前後 140 回でゲーム等の他 GPU プロセスなし）**: **`bench_anim_100` の frameMs p95 は 5.967 → 1.511 ms（目標 6.9ms 以下を達成）**、p50 4.199 → 0.972 ms。50 体 p95 3.369 → 1.249 ms、10 体 1.566 → 1.302 ms、1 体 1.142 → 1.257 ms。100 体の GPU total p50 は 3.942 → 0.830 ms、内訳 p50: shadow 2.2723 → 0.1116 / depth 0.5407 → 0.0113 / ao 0.2048 → 0.1997 / opaque 0.7557 → 0.3584 / resolve 0.0492 / bloom 0.0512 / tonemap 0.0195 / fxaa 0.0317 / transparent・particle・hud 0 ms。CPU の皮膚変形＋記録（otherRecordMs p50）は 2.204 → 0.438 ms、描画命令数 4835 → 83（三角形数 626,933 → 621,713）。**変更前は CPU 1 スレッド変形と 4 影カスケード込みの 4,835 ドロー（影 3,200 ドロー）が主因**でした。CPU 骨計算の準備（`cpuPrepareMs` p50）は 100 体で 0.183 ms、ディスパッチ記録 0.031 ms で、GPU 全体 0.830 ms の主因ではないため、`Game::buildDrawList` 由来の毎フレーム確保やクリップ名検索の置き換え（項目 3）は行っていません（100 体の残り CPU 時間はコマンド記録と passes 固定分）。点検修正後の再測定（GPU 空き状態、前後 nvidia-smi、交互 5 回の中央値）: **bench_anim_100 p50 4.073→1.013 / p95 6.230→1.561 ms（after 5 回すべて p95 ≤ 2.105 ms）**、cpuWork p50 2.295→0.485、GPU total p50 3.911→0.912、パス別 p50 after: shadow 0.1546 / depth 0.0338 / ao 0.1976 / opaque 0.3707 / resolve 0.0522 / bloom 0.0512 / tonemap 0.0195 / fxaa 0.0317、draws 4,835→83（before のパス別 p50: shadow 2.263 / depth 0.5407 / ao 0.214 / opaque 0.7567 / resolve 0.0471 / bloom 0.0502 / tonemap 0.0195 / fxaa 0.0307）。
- **アニメーションの無いシーン**: スキニング対象モデルが無いシーンでは準備ループ自体をスキップします（`skinning.skinnedCharacters=0`, `cpuPrepareMs=0`）。frameMs p50 / p95 は collector 0.880→0.871 / 1.485→1.585、bench_1k 1.325→1.319 / 1.905→1.889、bench_5k 2.945→2.942 / 4.450→4.349 ms（ラン間のばらつき内、GPU total p50 は 0.757→0.748 / 1.211→1.211 / 2.779→2.788、描画命令・三角形数は同一）。変更前画像との差分は collector / bench_1k / bench_5k すべて 0 px です。点検修正後の再測定（同じ条件・GPU 空き状態・交互 5 回）: frame p50/p95 collector 0.903/1.209→0.912/1.255、bench_1k 1.289/1.562→1.289/1.512、bench_5k 2.902/3.332→2.920/3.307 ms（GPU total p50 0.761→0.763 / 1.112→1.102 / 2.766→2.769、draws・tris 同一）。
- **検証（実行済み）**: `tools\build.bat` OK / `tools\playtest.bat` ALL OK（greedy PASS 9/9・628 frames・`stateHash=f3dd4c07d56f5920`）/ `validate --scene` で collector・bench_1k・bench_5k・bench_lights・bench_anim_1/10/50/100 すべて `--strict` PASS（エラー・警告 0）/ `tools\portability_check.bat` OK。`--gpu-debug` 付き `bench_anim_100`・`test_anim_cull`（1 体は画面外でスキップ: chars=2, culledView=1, culledShadow=4）・cap テスト・WARP `bench` はいずれも exit 0・`gpuErrors=0`。`play --gpu-debug` 5 秒・`AIEngineStudio.exe --scene ... --gpu-debug` 6 秒は正常終了・stderr 空。固定パーツ付きテストモデル（`humanoid_prop.glb`、前腕に静的パーツを子として追加）と Idle→Walk→Idle→Walk のフェード途中再切替を含む `test_anim_prop.json` で: **CPU 経路 vs 変更前 exe は最大 1 px（meanAbsDiff 8.1e-5）**、GPU vs CPU は転置読み修正後 `bench_anim_1/10/50/100` 全 120 フレーム・`test_anim_prop` 全 100 フレームで差>30 画素は最大 0/4/4/4・1 px（孤立輪郭 1 px、最大差 24/87/94/94・52）、**カリング ON vs `--no-cull` は 79 フレームすべて 0 px**、`--save-state`（frame 46・フェード途中）→ `--load-save` 再開は無中断実行と全フレーム 0 px。固定パーツは CPU/GPU とも同じマトリクス追従です。上限テスト: 260 体（`--no-cull`）で 248 体変形・12 体スキップの明確なメッセージ・exit 0/GPU エラー 0、8,193 関節の合成 GLB で骨上限スキップのメッセージ・exit 0/GPU エラー 0。モデル再読み込み: スキン付きモデルファイルを 87 回書き換えながら `bench` 3000 frames を `--gpu-debug` で実行し exit 0・stderr 空・`modelReloads=4`・`modelResources=1`・`textureResources=3`・`srvSlotsInUse=0`・`resolutionResources=14` でリソース増加なし。変更前後画像・差分 JSON は `reports/compare/sprint36/`（git 対象外、`before_*.png` / `after_*.png` / `after_*_cpu.png` / `diff_*.json`）。
- **最終 exe 再測定（2026-12-27 05:30〜06:00、Sprint 36 実行ファイル 7fc52c1、1920×1080・Release・high・5 回中央値の予定）**: 開始直前は GPU 空き（利用 2〜6%）で 1080p 50% の 5 回（frameMs p50/p95 0.7217/1.1962ms、gpuMs total p50/p95 0.5775/0.6175ms、draws 224、resolutionResources 14、exit 0・gpuErrors 0）と 1080p 75% の 2 回（frame p50 1.0165/1.0119ms、gpu total p50 0.8561/0.8540ms）を取得しましたが、05:30:09 に `blender.exe` が使用開始し、5 分おきに最大 30 分待っても `PathOfExileSteam.exe` / `blender.exe` が GPU 使用中（55〜100%・VRAM 4.6〜7.1 GiB、終了させない）で空きませんでした。残りの解像度条件と `bench_lights` / `bench_anim_100` / `collector` / `bench_1k` / `bench_5k` の最終 exe 5 回中央値は**保留（GPU 使用中のプロセス名: PathOfExileSteam.exe / blender.exe）・性能の合否は未確認**です。詳細は `docs/ENGINE_UPGRADE_PLAN.md` 8 章。
- **未確認・制限**: Studio GUI でのスキン付きシーン表示の見た目確認は起動・`--gpu-debug` 生存のみ（GPU エラー 0）。RTX 4060 Ti 以外の実機は未確認（WARP は煙テスト）。ブレンドツリー・IK・モーフターゲット・ルートモーション、スキン付きモデルの骨盤/メッシュ単位のさらに細かいカリング、コンピュート結果の影・深度への読み戻しなし（すべて GPU 内で完結）。1 キャラクターの上限超過時はそのキャラクターをスキップします。

### ポストプロセス：FXAA・軽量ブルーム（Sprint 9）／MSAA 4x（Sprint 10）

- **MSAA 4x（Sprint 10、Sprint 26 で HDR 対応）**: メイン 3D パス（空＋メッシュ）を 4x MSAA の HDR `sceneColorMsaa_` に描画し、`ResolveSubresource` で 1x の HDR `sceneColor_` に解決してからポストパスへ渡します。RTV スロット 1 は MSAA 有効時 `sceneColorMsaa_`、1x フォールバック時は `sceneColor_` を指します。デプスは `D24_UNORM_S8_UINT` を 4x で作成し、DSV は `TEXTURE2DMS`。デバイスが HDR 色・深度の 4x MSAA に非対応の場合は自動的に 1x にフォールバックします（設定不要）。影パス・ポストパス・HUD は 1x のままです。
- **レンダーフロー**: メインカラーパス（空＋メッシュ）は HDR `sceneColor_` へ描画します。Sprint 26 の分割ポスト（ブルーム → トーンマップ → FXAA）を経て `offscreen_` に書き出し、HUD はその後に 2D パスで合成されるため、文字やボタンは FXAA/ブルーム/トーンマップの影響を受けません。
- **シーン JSON**: `render` に `"fxaa": true|false`（既定 true）、`"bloom": 0..3`（既定 0.25、0 で無効）、`"bloomThreshold": 0..1.5`（既定 0.85、露出前のリニア HDR 輝度しきい値）があります。既定値と異なる場合のみ `saveScene` が出力します。範囲外・型違いはロード時にエラー、`validate` でも検査します。
- **シェーダ**: `PostVSMain`（SV_VertexID のフルスクリーン三角形）と `BloomPrefilterPSMain` / `BloomDownPSMain` / `BloomUpPSMain` / `TonemapPSMain` / `FxaaPSMain`（`basic.hlsl` 末尾）。FXAA は 4 近傍＋中央の輝度からエッジ方向を求め、最大 ±8 テクセルで 2 タップ／4 タップのブレンドを行う簡易 FXAA 3.11 方式です（Sprint 9 の単一パス近似から、トーンマップ後の専用パスへ移行）。
- **バインディング**: ポスト専用ルートシグネチャ（param0 = ルート定数 `b5` 16 dword、param1 = `t5`、param2 = `t6`、静的サンプラ `s5` リニアクランプ）。`sceneColor_` / ブルーム / `ldrTarget_` の SRV は専用ヒープ `postSrvHeap_`（8 記述子）に置き、既存 SRV ヒープの index 割り当ては変えていません。RTV ヒープは 9 個です。
- **デモ**: `collector.json` は `"fxaa": true, "bloom": 0.25, "bloomThreshold": 0.85`。比較シーンと計測結果は「HDR 描画（Sprint 26）」を参照してください。
- **露出・グレーディング（Sprint 13、Sprint 26 でトーンマップパスへ移動）**: `render.exposure`（0.1..4、既定 1）、`render.saturation`（0..2、既定 1）、`render.contrast`（0.5..2、既定 1）。`tonemapGrade()` は `露出 → ACES 風トーンマップ → ガンマ → 彩度（Rec.709 ルーマ）→ コントラスト（表示空間の 0.5 中心）` の順で、Sprint 26 では `TonemapPSMain` から全画面へ 1 回だけ適用します。既定値と異なる場合のみ `saveScene` が出力、ロード時と `validate` で範囲検査。デモは `exposure:1.1, saturation:1.08, contrast:1.05`。
- **太陽色・強度（Sprint 18）**: `render.sunColor`（既定 `[1.0,0.93,0.80]`、0..4 のリニア乗算色）と `render.sunIntensity`（既定 3.0、0..20）を追加。Frame 定数 CB 末尾に `gSunColor`（rgb + 強度）を追加し、スロットを 192→256 float（1024B、ルート CBV の 256 バイト境界に合わせる）に拡張。`PSMain` の太陽放射は `sunColor * sunIntensity * shadow`。空の太陽グローは固定色のまま。Studio レンダー設定に太陽色ピッカーと強度スライダーを追加。デモは `sunColor:[1,0.9,0.78], sunIntensity:3.1`。
- **制限**: アンチエイリアスは FXAA＋4x MSAA のみ（SSAO/TAA なし）、ポストと MSAA は HUD の前まで。これらおよび MSAA の有無は Studio インスペクターの「レンダー設定」からも編集できます（Sprint 14）。MSAA の ON/OFF 切替は未対応（4x 対応デバイスでは常時 4x）。

### パーティクルエミッター（Sprint 11）

- **シーン JSON**: エンティティに `"emitter": { "rate": <毎秒>, "life": <秒>, "speed": <放射速度>, "size": <粒スケール>, "rise": <上昇速度>, "radius": <発生球半径> }` を追加。`rate > 0`・`life > 0`・`size > 0`・`speed >= 0`・`radius >= 0` をロード時と `validate` で検査（`rate*life > 512` は warning）。非アクティブなエンティティは放出しません。
- **シミュレーション**: `Game::updateParticles(dt)` が `Game::step` の固定ステップ内（フローイベント後・カメラ更新前）で、加算した放出量から粒を生成し、位置を積分、寿命切れを削除します。乱数は `particleRng_`（xorshift32、`scene.seed ^ 0x9E3779B9` で初期化）のみを使い、決定論的。最大 512 粒で打ち切り、放出量の端数は非アクティブ時に破棄します。
- **描画（Sprint 16 で加算合成ビルボード化）**: `buildDrawList` が粒を `sprite = true` の `DrawItem`（`mesh = plane`, スケール = 粒サイズ × 2.6）として追加。`SceneGpu` の不透明パスは `sprite` をスキップし、不透明描画後に専用の `particlePso_`（メインのルートシグネチャを共有、加算ブレンド `ONE + ONE`、深度テストあり・深度書き込みなし、MSAA 対応）で描画します。頂点シェーダ `ParticleVSMain` が `b1` の平行移動とスケールを使い、`gCamRight` / `gCamUp`（Frame 定数末尾、192/192 float）でカメラ向きの四角形に展開。ピクセルシェーダ `ParticlePSMain` は UV 中心からの距離で二乗のソフトグローを作り、`color` と `emissive` を加算合成します。影は落としません。
- **重力・抗力・フェード（Sprint 26）**: `emitter` に任意の `"gravity"`（-30..30 m/s²、既定 0）と `"drag"`（0..10 /秒、既定 0）を追加。`Game::updateParticles` が速度へ重力加速度と指数的な減衰（`v *= max(0, 1 - drag*dt)`）を適用します。描画では寿命に応じて色・発光を `(1 - age/life)^2` でフェードアウトさせ、粒が消える瞬間のポップを防止。`validate` が範囲を検査、Studio のパーティクル欄に重力・抗力スライダーを追加。デモの `motes_center` は `drag: 0.8`、`motes_warm` は `gravity: -0.12, drag: 0.5`。
- **状態**: 粒は演出用で `Game::saveStateJson` の対象外・`stateHash` にも影響しません。`reset()` で消去＆シード初期化。デモ `collector.json` に `motes_center`（青）・`motes_warm`（暖色）の 2 エミッターを追加（エンティティ数 25）。`watch --frames 90` のスクショで青い粒のクラスタと暖色の粒を確認済み。
- **制限**: 粒は加算合成のソフトな円形ビルボード（テクスチャなし・年齢で縮小しながらフェードアウト）。半透明テクスチャ／ソフトパーティクル／深度フェード／リボン／GPU パーティクルは未対応。パーティクル状態のセーブ／復元はしません。

### ステレオ定位（Sprint 12）

- **再生時パン**: `AudioEngine::playEvent(ev, listenerPos, listenerRight)` が、音源位置 − リスナー位置 の水平ベクトルをカメラの右ベクトル（`audioListenerRight(eye, target)` = forward を XZ に射影したものの右 90°）へ射影し、`-0.85..+0.85` のパン値に変換します。
- **XAudio2**: モノラルクリップ（`nChannels == 1`）かつマスターボイスが 2ch のとき、`IXAudio2Voice::SetOutputMatrix(master, 1, 2, matrix)` で左右ゲインを設定（中央 1/1、右へ寄るほど左を減衰、左へ寄るほど右を減衰）。ステレオクリップや 2ch 以外の出力では従来どおり距離減衰のみです。
- **呼び出し**: `main.cpp` の play / watch と `studio.cpp` の再生ループが `game.camera.eye/target` から右ベクトルを計算して渡します。音声のシミュレーション（`SoundEvent`・`soundEvents`・`stateHash`）は従来どおり位置と音量のみで不変です。
- **制限**: OGG 等の圧縮音源は未対応（WAV 16bit PCM のみ）。XAudio2 の出力マトリクスはモノラル→ステレオのみ有効で、ステレオ音源の回転・HRTF は未対応。難聴環境での自動テストはできません（ビルド・playtest・validate のみ確認）。

### 半透明メッシュ（Sprint 17）

- **シーン JSON**: エンティティに `"opacity": 0..1`（既定 1）を追加。1 未満の手続きメッシュは半透明として扱います。値域外はロード時エラー、`validate` でも error。glTF/GLB モデルに指定した場合は無視され warning になります（モデルは不透明のまま）。
- **描画**: 不透明パスと影パスは `opacity < 1` の項目をスキップし、不透明メッシュの後にカメラ距離の遠い順（バック・トゥ・フロント）で `transparentPso_` に切り替えて描画します。ブレンドは `SRC_ALPHA / INV_SRC_ALPHA`、深度テストは `LESS_EQUAL`、**深度書き込みなし**、MSAA の色ターゲットにそのまま描画されます。続くパーティクルの加算パス → MSAA 解決 → ポスト → HUD の順は変わりません。
- **シェーダ**: b2 ルート定数を 8 → **12 float** に拡張し（`Material` に `float4 gExtra` を追加）、`gExtra.x` を不透明度として `PSMain` が `float4(grade(color), opacity)` を返します。既存の不透明描画は 1.0 を渡します。
- **デモ**: `collector.json` に半透明の `glass_cube`（pos [2,1,4], scale 1.6、水色、roughness 0.12、opacity 0.35）を追加（エンティティ数 26）。`watch --frames 12` のスクショで背景のグリッドが透けるガラス調の立方体を確認済み。
- **制限**: 透過の並び替えはオブジェクト単位（メッシュ内の三角形ソートなし）、影は落とさない、屈折・フレネル反射・半透明テクスチャ・glTF の alphaMode は未対応です。粒子は専用の加算合成パスで別扱いです。

### Studio ライト編集（Sprint 19）

- レンダー設定の「ローカルライト (render.lights)」で、ポイントライトの追加（最大 256 灯、Sprint 35）と各ライトの削除ができます。各ライトは折りたたみヘッダに種類・位置・強度を表示し、展開すると **種類（point / spot）・位置・色・強度・範囲**、spot の場合は **照射方向・内側/外側コーン角度** を編集できます（内側 < 外側になるよう自動調整）。
- 256 灯を超えた場合は赤い警告を表示（描画は先頭 256 灯、`validate` はエラー）。変更は既存の `changed` → `applySceneEdit` → 保存でシーン JSON の `render.lights` に反映されます。

### 初期回転 yawDeg（Sprint 20）

- エンティティの `transform` に `"yawDeg"`（度、既定 0）を追加。`Game::reset()` で `Entity::yaw = yawDeg * π/180` として初期化し、`motion.spin` がある場合はそこに加算されます。手続きメッシュ・glTF/GLB モデル・ライトの向きとは無関係に描画の Y 回転へ反映されます。
- `solid` の箱コライダーは軸平行のままなので、`yawDeg` が 360 の倍数でない場合は `validate` が warning を出します（描画と衝突がずれるため）。`player` の `yawDeg` は無視され warning になります。
- Studio インスペクターのトランスフォーム欄に「初期回転 (yawDeg)」スライダー（-180..180、AlwaysClamp）を追加。デモでは `robot` に `yawDeg: 24` を設定しています。

### フローからの効果音（Sprint 30）

- `flow.events` に `action: "sound"` を追加。`"sound": "<audio.sfx の名前>"` を指定すると、条件成立時に `target` エンティティの位置から SFX を 1 回再生イベントとして発行します（`trigger:` 条件なら発生のたび、それ以外は一度きり）。例: `{ "when": "trigger:robot:enter", "action": "sound", "target": "robot", "sound": "trigger" }`
- `Game::updateFlowEvents()` が `soundEvents` に `{name: sound, pos: target.pos, volume: 1.0}` を追加するだけで、`stateHash` や決定論には影響しません。ランタイム/Studio の既存の音声再生・ステレオ定位がそのまま適用されます。
- `validate` は `sound` 未指定を error、`audio.sfx` に未定義の名前を warning にします。`scene.cpp` は `sound` を parse/save します。デモ `collector.json` 自体にはイベントを追加していません（挙動を変えないため）。

### Studio 移動ギズモ（Sprint 31）

- 停止中（編集モード）でエンティティを選択すると、ビューポート上に **X（赤）/ Y（緑）/ Z（青）の移動ギズモ** を表示します。軸ハンドルをマウスで左ドラッグすると、そのワールド軸に沿って選択エンティティの `transform.pos` を移動できます（ドラッグ量はカメラ距離に応じたスクリーン投影から換算）。
- ギズモはエディタカメラ（停止中）のみ表示し、再生中は非表示です。ドラッグ中は `applySceneEdit` → `dirty` 更新され、保存でシーン JSON に反映されます。`showHud` の HUD プレビュー中もギズモは表示されます。
- ビューポート下部の操作ヒントに「左ドラッグ: 軸ギズモで移動」を追加。回転・スケールギズモは未対応です。

### エディタ GUI（`AIEngineStudio.exe`）

```bat
tools\studio.bat
:: または
build\bin\AIEngineStudio.exe [--scene <file>] [--gpu-debug] [--warp]
```

`tools\studio.bat` は `AIEngine/` に移動してから起動するので、`scenes/` `shaders/` `shots/` `reports/` が `AIEngine/` 内のものを直接使う。exe を直接起動した場合はカレント → exe 隣の順に解決する。

`--gpu-debug` はランタイムと同じく D3D12 デバッグレイヤーを有効にし、ERROR/CORRUPTION をコンソールと標準エラーへ出す（1 件でもあれば終了コード 1）。`--warp` で WARP を使う。起動ログに `GPU: <GPU名>  debugLayer=on|off` を出す。

#### レイアウト（UE / Unity のエディタを参考）

```
┌─────────────────────────────────────────────────────────────────────┐
│ ファイル  編集  ヘルプ                                  AIEngine Studio v0.1 │
├─────────────────────────────────────────────────────────────────────┤
│ シーン名   [▶ 再生/■ 停止] [|| 一時停止] [>| 1コマ進む] [リセット] 操作: 手動▾ │ [保存]
├───────────────┬─────────────────────────────────┬───────────────────┤
│ ヒエラルキー     │ ビューポート                        │ インスペクター        │
│ ・検索          │ ・エディタカメラ / ゲームカメラ切替       │ ・選択中エンティティの  │
│ ・追加/複製/削除  │ ・右ドラッグ回転 / 中ドラッグ平行移動 /     │   全コンポーネント調整  │
│ ・色スウォッチ     │   ホイールズーム / ダブルクリック注視     │ ・シーン設定          │
│ ・[P][C][D] 印   │ ・停止中=エディタカメラ、再生中=ゲームカメラ │   (カメラ/プレイヤー/  │
│               │                                 │   レンダー)          │
├───────────────┴─────────────────────────────────┴───────────────────┤
│ [コンテンツ] [プレイテスト] [リプレイ] [設定] [レビュー] [コンソール] [AIメモ] │
│  コンテンツ : scenes / shaders / shots / reports の一覧・プレビュー       │
│  プレイテスト : ボット選択 → ヘッドレス実行 → 合否チェック・イベント表      │
│  リプレイ : 入力の録画・リプレイ再生・コマ送りスクラブ・HUD/コライダー/デバッグ │
│  設定   : 音量・言語・キー割当・画質/内部解像度/フルスクリーン・セーブ/ロード │
│  レビュー : git status / diff --stat / 直近コミット（読み取り専用）         │
│  コンソール : 操作ログ・エラー（色分け）                                 │
│  AIメモ   : 気づいた点を書いて保存 → ai_notes.json に追記（AI が読む）     │
├─────────────────────────────────────────────────────────────────────┤
│ ● 停止中  フレーム 0 (0.00s)  収集 0/9  選択: player   AIEngine Studio 0.1 │
└─────────────────────────────────────────────────────────────────────┘
```

#### Studio の操作

| 場所 | 操作 | 内容 |
|---|---|---|
| ツールバー | **▶ 再生 / ■ 停止** | シミュレーション開始・停止（停止でシーン初期状態に戻る） |
| ツールバー | **|| 一時停止 / ▶ 再開** | 再生の一時停止・再開 |
| ツールバー | **>| 1コマ進む** | 一時停止中に 1 フレームだけ進める（Unity の Step） |
| ツールバー | **操作** | `手動`（ビューポート上で WASD / 矢印 / Space）または `ボット: greedy / idle / wander` |
| ツールバー | **保存 (Ctrl+S)** | インスペクターでの編集をシーン JSON に書き戻す（`*` が未保存マーク） |
| ビューポート（停止中） | 右ドラッグ / 中ドラッグ / ホイール / ダブルクリック | 回転 / 平行移動 / ズーム / 選択中のエンティティに注視 |
| ヒエラルキー | クリック / ダブルクリック / ＋追加・複製・削除 | 選択 / カメラ注視 / エンティティ操作（`player` は削除不可） |
| インスペクター | 各ウィジェット | メッシュ・位置・スケール・色・発光・グリッド床・物理（動く球/固体/トリガー）・コレクティブル・モーション・シーン設定（カメラ/プレイヤー/レンダー/サウンド/フロー）を即時反映 |
| コンテンツ | カテゴリ選択 → ファイル選択 | テキスト系はプレビュー表示、シーンは「このシーンを開く」で切替 |
| プレイテスト | ボット・最大フレーム → 自動プレイを実行 | 現在のシーン内容でヘッドレス実行し、合否・チェック・収集イベント・トリガー/接触/サウンド件数を表示。`reports/studio_playtest.json` に保存 |
| リプレイ | 録画開始/停止・読込・スライダー・前後ボタン・表示切替 | 入力の録画（`replays/studio_replay.json`）・リプレイ再生・任意フレームへの再計算スクラブ。「HUDを表示」「コライダーを表示」切替 |
| 設定 | 音量スライダー・言語・キー割当・画質プリセット・内部解像度(50..100%)・フルスクリーンで起動・スロット1セーブ/ロード | `settings.json` を即時反映＆自動保存（git 対象外）。言語を変えると HUD の `textKey` が切替。`saves/slot1.json` へ保存/一時停止状態で復元 |
| レビュー | 更新ボタン / 自動更新（180 フレームごと） | 現在のブランチ・変更ファイル・差分統計・直近コミットを表示（読み取り専用。コミット/PR は CLI / GitHub で行う） |
| ホットリロード | 外部変更の自動検知 | シーン JSON（20 フレームごと）、テクスチャ/モデル（mtime）、シェーダ `shaders/basic.hlsl`（20 フレームごとに `SceneGpu` を再初期化） |
| コンソール | 色付きログ | 起動・保存・ライブリロード・テスト結果・エラー |
| AIメモ | テキスト入力 → メモを保存 | `ai_notes.json` に追記（シーン・エンティティ・時刻つき）。AI への修正依頼に使う |

#### AI と人間の共編集（ホットリロード）

- Studio は 20 フレームごとにシーン JSON の更新時刻を確認し、**未保存の編集が無ければ自動で再読込**する。AI や他メンバーが JSON を書き換えると Studio に即反映され、コンソールに「外部変更を検知してシーンを再読込しました」と出る
- Studio 側に未保存の変更（`*`）がある間は外部変更を保留する（保存すると解消）。外部ファイルが壊れている場合はエラーをログに出し、次の変更まで再試行しない
- 保存は**同じスキーマ・同じキー順・6 桁有効数字**の読みやすい JSON で書き出す（元のシーンと diff が取りやすい）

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
  "events": [ { "orb": "orb_01", "frame": 38, "time": 0.6333 } ],
  "triggerEvents": [ { "entity": "robot", "phase": "enter", "frame": 79, "time": 1.3 } ],
  "contactEvents": [ { "entityA": "world", "entityB": "bouncer_03", "phase": "begin", "frame": 34, "time": 0.55 } ],
  "soundEvents": [ { "name": "collect", "pos": [ -6.5, 1.0, 6.5 ], "volume": 1.0 } ],
  "distanceTraveled": 65.91,
  "metrics": {
    "maxAbsX": 10.5, "maxAbsZ": 10.158, "minPlayerY": 0.5, "maxPlayerY": 0.5,
    "longestSlowStreakSeconds": 0.0, "finalPlayerPos": [ ... ], "stateHash": "f3dd4c07d56f5920"
  },
  "thresholds": { "stuckAfterSeconds": 2.5, "boundsEpsilon": 0.02, "groundEpsilon": 0.02 },
  "checks": [
    { "name": "all_collectibles_collected", "passed": true, "detail": "9/9 collected, cleared=true" }
  ]
}
```

`--log` の JSONL（1 行 1 JSON）の主なキー:
`frame`, `time`, `player [x,y,z]`, `vel [vx,vy,vz]`, `collected`, `total`, `cleared`, `nearestOrb`, `nearestDist`, `speed`, `input [x,z]`

### AI への依頼メモ（`ai_notes.json`）

Studio の「AIメモ」タブで保存すると、プロジェクトルート（`scenes/collector.json` があるフォルダ。`tools\studio.bat` から起動した場合は `AIEngine/ai_notes.json`）に以下の形式で追記される。AI はこれを読んで修正内容を判断する。`ai_notes.json` はローカルメモなのでコミットしない（`.gitignore` 済み）。

```json
{
  "notes": [
    {
      "id": "note_1797469800",
      "created": "2026-12-17 21:10:00",
      "scene": "scenes/collector.json",
      "entity": "player",
      "text": "自機の色をもう少し明るくして"
    }
  ]
}
```

---

## ディレクトリ構成

```
AIEngine/
├─ CMakeLists.txt
├─ README.md / AGENTS.md / llms.txt     ← 人間用・AI 用ドキュメント
├─ docs/studio.png                       ← Studio のスクリーンショット
├─ shaders/basic.hlsl                    ← HLSL（メッシュ/影/空・起動時コンパイル）
├─ scenes/collector.json                 ← デモシーン（テキスト JSON）
├─ assets/textures/crate.png             ← サンプルテクスチャ（木箱）
├─ assets/models/robot.glb               ← サンプル glTF モデル（Blender 4.5 で生成）
├─ assets/sounds/*.wav                   ← サンプル効果音・BGM（16bit PCM: collect/jump/clear/trigger/bgm）
├─ locales/ja.json / en.json             ← ローカライズ文字列テーブル（HUD の textKey 用）
├─ third_party/imgui/                    ← Dear ImGui（MIT、docking ブランチ 59cd7ca、必要ファイルのみ）
├─ third_party/cgltf/                    ← cgltf（MIT、glTF/GLB パーサの単一ヘッダ）
├─ third_party/JoltPhysics/              ← Jolt Physics 5.7.0（MIT、Jolt/ と Build/ のみ vendoring）
├─ tools/build.bat                       ← ビルド（ランタイム + Studio）
├─ tools/studio.bat                      ← Studio を AIEngine/ から起動
├─ tools/playtest.bat                    ← 自動テスト
├─ tools/watch_demo.bat                  ← 可視オートプレイをワンクリック実行
├─ tools/package.bat / package.ps1       ← 配布用 zip（dist/AIEngine-<ver>-win64.zip）を作成
├─ tools/portability_check.bat/.ps1      ← 開発 PC 依存（絶対パス・BOM・vendored 欠落）の検査
├─ ../.github/workflows/ci.yml           ← GitHub Actions CI（build / validate / playtest / replay 一致）
├─ src/
│  ├─ main.cpp                           ← ランタイム CLI・play/watch/sim ループ
│  ├─ studio.cpp                         ← AIEngine Studio（ImGui + D3D12 の GUI）
│  ├─ game.h/.cpp                        ← 決定論的シミュレーション（Game::step）。描画に非依存
│  ├─ bot.h/.cpp                         ← ボット（Bot）、計測・チェック（Playtest）、ヘッドレス実行ヘルパ
│  ├─ input.h/.cpp                       ← 入力スクリプト（録画/再生 JSON）・XInput ゲームパッド（動的ロード）
│  ├─ hud.h                              ← HUD ウィジェット定義・HudContext・HudFrameInput
│  ├─ font_atlas.h/.cpp                  ← GDI による日本語グリフアトラス（1024² RGBA、オンデマンド生成）
│  ├─ hud_gpu.h/.cpp                     ← HUD 2D 描画パス（HudVSMain/HudPSMain、アルファブレンド、頂点リング）
│  ├─ localization.h/.cpp                ← locales/<lang>.json の読み込みと tr()
│  ├─ audio.h/.cpp                       ← XAudio2 音声エンジン（WAV 読み込み・BGM フェード・3D 距離減衰）
│  ├─ settings.h/.cpp                    ← settings.json（音量・言語・キー割当）と VK 名変換
│  ├─ savegame.h/.cpp                    ← セーブファイル（saves/slot1.json）の書き出し・読み込み
│  ├─ validate.h/.cpp                    ← シーン検証（エンティティ・HUD・ロケール・WAV・アセット参照）
│  ├─ image_diff.h/.cpp                  ← スクリーンショット差分（meanAbsDiff / rmse / changed bbox）
│  ├─ gif.h/.cpp                         ← GIF89a/LZW 録画（RGB332 パレット・ループ・ダウンスケール）
│  ├─ crashlog.h/.cpp                    ← 未処理例外フィルタと reports/crash_*.txt 書き出し
│  ├─ steam_bridge.h/.cpp                ← Steamworks 動的ロードの差し込み口（steam_api64.dll 任意）
│  ├─ mcp_server.h/.cpp                  ← MCP サーバー（stdin/stdout JSON-RPC 2.0・5 ツール）
│  ├─ scene.h/.cpp                       ← scene JSON の読み込み・検証・書き出し（saveScene）
│  ├─ json.h/.cpp                        ← 最小 JSON パーサ/シリアライザ（キー順保持）
│  ├─ scene_gpu.h/.cpp                   ← D3D12 シーン描画（影・テクスチャ・モデル・空・HUD。ランタイムと Studio で共有）
│  ├─ gltf_loader.h/.cpp                 ← glTF/GLB 静的モデルの CPU ローダ（cgltf 使用）
│  ├─ physics.h/.cpp                     ← Jolt Physics ラッパー（剛体・キャラクター・レイキャスト）
│  ├─ renderer.h/.cpp                    ← ランタイム用レンダラ（スワップチェーン・Present・PNG 読み戻し）
│  ├─ platform_win32.h/.cpp              ← Win32 ウィンドウ・キーボード入力
│  ├─ png.h/.cpp                         ← WIC による PNG 保存
│  └─ vecmath.h                          ← ベクトル演算
├─ build/bin/AIEngine.exe                ← ランタイム（git 対象外）
├─ build/bin/AIEngineStudio.exe          ← Studio（git 対象外）
├─ reports/                              ← レポート/ログ（git 対象外）
├─ replays/                              ← Studio の録画入力スクリプト（git 対象外）
├─ saves/                                ← セーブファイル（git 対象外）
├─ settings.json                         ← ユーザー設定（git 対象外、無ければ既定値）
├─ dist/                                 ← tools\package.bat の配布物（git 対象外）
└─ shots/                                ← スクリーンショット（git 対象外）
```

## 設計のキモ（AI ファースト + 人間は GUI で最終調整）

1. **テキストが正本** — シーン・レポート・ログ・AI メモは JSON。差分レビューも AI の読み書きも簡単。Studio は独自のバイナリ形式を持たず、同じ JSON を読み書きするだけ
2. **同じコードで人間もボットもプレイ** — ボットは `InputState` を返すだけ。Studio の手動操作も同じ経路
3. **ヘッドレスの決定論的テスト** — `Game::step(InputState, 1/60)` は GPU もウィンドウも触らない。Studio のプレイテストタブも同じヘッドレス実行ヘルパを使う
4. **AI が自分の目で見る仕組み** — `watch --shots` がレンダリング結果を PNG に読み戻す。Studio 自身の画面も Win32 の `PrintWindow` で取得して AI が確認できる
5. **描画パスの共有** — `SceneGpu` がオフスクリーン RT に描画し、ランタイムはスワップチェーンへコピー、Studio は SRV としてビューポートに表示。表示とスクショの絵が一致する
6. **二つの窓** — AI は CLI / JSON、人間は Studio。互いの変更はライブリロードで溶け合う

## 3 人チーム + AI での進め方

- 各自の AI にはまず **`AGENTS.md`** と **`llms.txt`** を読ませる（このリポジトリの前提・規約・API を書いてある）
- 変更前後で必ず `tools\build.bat` と `tools\playtest.bat` を実行。Studio の見た目を変えたら、PrintWindow でスクショを取って確認する
- 人間は Studio で最終調整し、気づいた点は「AIメモ」に残す → AI が `ai_notes.json` を読んで修正
- 担当を分けやすい領域: ゲームロジック/シーン設計（`game.cpp`, `scenes/`）、描画・シェーダ（`scene_gpu.cpp`, `shaders/`）、Studio UI（`studio.cpp`）、テスト・ボット・ツール（`bot.cpp`, `main.cpp`, `tools/`）
- 外部ライブラリ追加・シーン仕様・CLI の変更は `llms.txt` と README を更新して共有する

## ロードマップ

| スプリント | 内容 | 状態 |
|---|---|---|
| **Phase 0** | ネイティブ D3D12 描画、テキストシーン、決定論的 60Hz、可視/ヘッドレス実行、ボット自動テスト、スクショ読み戻し、JSON レポート | 完了 |
| **Sprint 0** | 共通コアライブラリ化（`aie_core`）、`SceneGpu` 分離、**AIEngine Studio**（ヒエラルキー / ビューポート / インスペクター / 再生・停止・一時停止・1コマ送り / コンテンツ / プレイテストハブ / コンソール / AIメモ）、シーン書き出し、ライブリロード | 完了 |
| **Sprint 1** | 描画・アセットのコア：シャドウマップ（PCF）、PNG テクスチャ、glTF/GLB 静的モデル（cgltf）、グラデーション空（星・太陽グロー）、リニアライティング＋フィルミックトーンマップ＋ガンマ、サンプルアセット（木箱テクスチャ・Blender 製ロボット GLB）、Studio の PNG プレビュー・テクスチャ/モデルパス編集 | コア完了（スキニング/モーフ、PBR メタリック/IBL、SSAO/ブルーム/FXAA、パーティクル、可変解像度/フルスクリーン、インスタンシング/LOD、ギズモは次スプリント以降） |
| **Sprint 2** | 物理・ゲームプレイ全部：Jolt Physics、キャラクターコントローラ、レイキャスト・衝突イベント、カメラリグ、ゲームパッド・アクションマップ、状態機械・トリガー・タイマー・スポーン、シーン遷移、入力スクリプト録画/再生。Studio：コライダー可視化・編集、リプレイのコマ送り | コア完了（Jolt 統合・PhysicsWorld・キャラクターコントローラ・動く球/床/壁/固体箱コライダー・接触/トリガーイベント・カメラリグ4種＋壁補正＋シェイク・XInput ゲームパッド・入力スクリプト録画/再生・Studio コライダー可視化/リプレイタブ/インスペクター編集。汎用状態機械・タイマー・スポーン・シーン遷移、カプセル/メッシュコライダー、キーコンフィグ UI、ギズモは次スプリント以降） |
| **Sprint 3** | UI・音・セーブ全部：フォント/HUD（日本語）、UI キット、WAV/OGG・3D サウンド・BGM クロスフェード・ミキサー、ローカライズ、セーブ、設定、キーコンフィグ。Studio：音調整、UI プレビュー | コア完了（HUD 2D パス＋GDI 日本語アトラス＋JSON hud 定義、XAudio2 WAV 再生・BGM フェード/クロスフェード・3D 距離減衰・`soundEvents`、settings.json・音量/言語/キー割当・Studio 設定タブ、saves/slot1.json セーブ/復元・F5/F9・CLI `--load-save/--save-state`、ja/en ローカライズ、タイトル/ポーズ/クリアのフロー、60Hz 実時間ペーシング。OGG 音源、ボタン等のインタラクティブ UI、パンニングは次スプリント以降） |
| **Sprint 4** | 公開・AI ループ全部：MCP サーバー、ホットリロード完全版、デバッグオーバーレイ、動画/GIF 記録、シーン検証コマンド、CI、配布用パッケージング、クラッシュログ、Steamworks 差し込み口、AI レビュー＋画像比較。Studio：変更レビュー、承認待ちキュー | コア完了（`validate`・`image-diff`・`mcp`（5 ツール）・`--gif` 録画・F3 デバッグオーバーレイ・クラッシュレポート・Steamworks 動的ロード差し込み口・CI workflow・`tools\package.bat`・Studio シェーダーホットリロード/デバッグ情報/レビュータブ。動画（MP4/WebM）録画は GIF のみ、PR 承認待ちキューの直接連携は未実施） |
| **Sprint 5（随時）** | インタラクティブ UI：HUD の `button` ウィジェット（ホバー/押下/クリック・action 実行）、ランタイムのマウス入力（`Window` のクライアント座標・押下位置保持）、タイトル/ポーズ/クリア画面のボタン化。移植性ガード `tools\portability_check.bat` と CI ステップ | コア完了（button の start/pause/resume/restart/quit/save/load、`play` でのクリック動作を確認。Studio ビューポート内のボタンクリックは対象外＝ツールバー操作） |
| **Sprint 6（随時）** | 宣言的フローイベント：`flow.events`（`time:` / `frame:` / `collected:` / `trigger:<id>:enter|exit` / `cleared` → `activate` / `deactivate` / `spawn` + `at`）、初期非表示 `active:false`、セーブへのフロー状態保存 | コア完了（タイマー/トリガー/収集/クリアの各条件・validate 検査・セーブ再開一致を確認。`nextScene` によるシーン遷移・状態機械の明示的ステートは未実装） |
| **Sprint 7（随時）** | 表現力強化：PBR マテリアル（Cook-Torrance GGX・metallic/roughness・glTF 係数読み込み）、手続き IBL、最大 8 灯の point / spot ライト、`render.lights` と `metallic`/`roughness` の parse/save/validate、デモシーンへのライト配置 | コア完了（`watch` スクショで描画確認・`validate --strict` PASS・playtest ALL OK） |
| **Sprint 8（随時）** | マテリアルマップ：`normalTexture`（微分 TBN 接空間法線マップ）・`ormTexture`（R=AO/G=roughness/B=metallic）、既定フォールバックテクスチャ、ルートシグネチャに `t3`/`t4` テーブル追加、validate の PNG 検査、デモ木箱へ適応 | コア完了（`watch` スクショで金属バー/木目の差を確認・`validate --strict` PASS・playtest ALL OK） |
| **Sprint 9（随時）** | ポストプロセス：3D シーンを専用 `sceneColor_` に描画し、FXAA＋軽量ブルームのフルスクリーンパスを追加。`render.fxaa`/`bloom`/`bloomThreshold` の parse/save/validate、HUD はポスト後に合成 | コア完了（FXAA/ブルーム ON/OFF の image-diff で差を確認・`validate --strict` PASS・playtest ALL OK） |
| **Sprint 10（随時）** | MSAA 4x：3D シーンを 4x MSAA ターゲットへ描画し `ResolveSubresource` で `sceneColor_` へ解決。深度 4x、フォールバック 1x 自動判定、ポスト/HUD は 1x のまま、`shutdown` のリソース解放整理 | コア完了（Sprint 9 スクショとの image-diff で全オブジェクト輪郭に 1304 px の差を確認・`validate --strict` PASS・playtest ALL OK） |
| **Sprint 11（随時）** | 決定論的パーティクル：`emitter` コンポーネント（rate/life/speed/size/rise/radius）、`Game::updateParticles`（xorshift・固定ステップ）、ダイヤメッシュの `DrawItem` 追加、validate 検査、デモに青・暖色の 2 エミッター | コア完了（`watch --frames 90` スクショで粒を確認・`validate --strict` PASS・playtest ALL OK・hash 維持） |
| **Sprint 12（随時）** | 音のステレオ定位：`audioListenerRight`＋`playEvent` のパン値、XAudio2 `SetOutputMatrix`（モノラル→ステレオの左右ゲイン）、play/watch/Studio の呼び出し更新 | コア完了（ビルド・playtest・validate・移植性ガード OK。OGG/HRTF・実機聴感テストは未対応） |
| **Sprint 13（随時）** | 露出・カラーグレーディング：`render.exposure`/`saturation`/`contrast`、`grade()` を 露出→ACES→ガンマ→彩度→コントラスト に更新、Frame 定数に `gGrade`、validate 検査、デモ値設定 | コア完了（スクショで明るさ・彩度の変化を確認・ビルド/playtest/validate/移植性ガード OK） |
| **Sprint 14（随時）** | Studio インスペクター拡張：エンティティの `normalTexture`/`ormTexture` パス・`metallic`/`roughness` スライダー、`emitter` パラメータ（rate/life/speed/size/rise/radius）編集、レンダー設定に露出/彩度/コントラスト・FXAA・ブルーム強度/しきい値スライダーを追加 | コア完了（ビルド/playtest/validate/移植性ガード OK・Studio 起動確認） |
| **Sprint 15（随時）** | glTF マテリアルマップ：`normalTexture`（緑反転フラグを gColor.a で伝搬）と `metallicRoughnessTexture`（ORM として AO/roughness/metallic を適用）を読み込み、モデル描画で t3/t4 とフラグを設定 | コア完了（一時的な埋め込みテクスチャ glTF で読み込み・描画確認、playtest/validate/移植性ガード OK） |
| **Sprint 16（随時）** | 加算合成ビルボードパーティクル：`DrawItem::sprite`、`particlePso_`（加算ブレンド・深度テストのみ・MSAA 対応）、`ParticleVSMain`/`ParticlePSMain`、Frame 定数に `gCamRight`/`gCamUp`（192/192 float）、`buildDrawList` の粒を平面ビルボード化 | コア完了（`watch --frames 90` スクショで青色・暖色のソフトグローを確認・playtest/validate/移植性ガード OK） |
| **Sprint 17（随時）** | 半透明メッシュ：`opacity`、b2 を 12 float 化（`gExtra.x`）、`transparentPso_`（α ブレンド・深度書き込みなし・MSAA 対応）、奥から手前のソート、影スキップ、validate/Studio スライダー、デモ `glass_cube` | コア完了（`watch` スクショでガラス調の立方体を確認・playtest ALL OK・validate --strict PASS） |
| **Sprint 18（随時）** | 太陽色・強度：`render.sunColor` / `sunIntensity`、Frame 定数に `gSunColor`（256 float スロット）、`PSMain` の太陽放射へ反映、parse/save/validate、Studio スライダー、デモ値設定 | コア完了（`watch` スクショ確認・playtest ALL OK・validate --strict PASS・負例 sunIntensity=25 で exit 1） |
| **Sprint 19（随時）** | Studio ライト編集：`render.lights` の追加（最大 8 灯）・削除、種類 point/spot、位置・色・強度・範囲・照射方向・コーン角度の編集 UI、8 灯超過の警告 | コア完了（ビルド/playtest/validate/移植性ガード OK） |
| **Sprint 20（随時）** | 初期回転 `yawDeg`：`EntityDef::yawDeg` → `Entity::yaw` 初期化、`transform.yawDeg` の parse/save、validate の solid/player 警告、Studio トランスフォーム欄スライダー、デモ `robot` に 24° | コア完了（ビルド/playtest/validate --strict PASS/移植性ガード OK・`watch` スクショ確認） |
| **Sprint 26（随時）** | パーティクル強化：`emitter.gravity` / `emitter.drag`、寿命による色・発光のフェードアウト `(1-t)^2`、validate 範囲検査、Studio スライダー、デモ値設定 | コア完了（ビルド/playtest/validate --strict PASS/移植性ガード OK・負例 drag=20 で exit 1） |
| **Sprint 30（随時）** | フロー効果音：`flow.events` の `action: "sound"` と `sound` フィールド、target 位置からの `SoundEvent` 発行、parse/save、validate（未指定 error・未定義 SFX warning） | コア完了（一時シーンで `trigger:robot:enter` → `soundEvents` 2 件（組み込み1＋フロー1）を確認・hash 非影響・playtest/validate/移植性ガード OK） |
| **Sprint 28（随時）** | カスケードシャドウ：1〜4 枚の `Texture2DArray`、テクセルスナップ、比較サンプラ 3×3 PCF、境目ブレンド、カスケードごとのライト側カリング、プリセットの（カスケード数 × 解像度）対応、Frame 定数 256 float 全使用、ルートシグネチャ v6（b7） | コア完了（ビルド/playtest ALL OK・validate --strict PASS・GPU エラー 0・カリング ON/OFF 0 px・連続 30 枚の揺れ RMS 0.011 px・影の倍率比較・前後画像/ベンチ/8 章更新） |
| **Sprint 29（随時）** | 環境光と遮蔽：1 サンプル深度プリパス＋ハーフ解像度 SSAO（環境光・IBL のみに適用、半透明は対象外）、空・太陽設定から実行時生成する HDR 環境マップ IBL（GGX スペキュラ・拡散照射・BRDF LUT、素材追加なし）、`render.ao`/`aoRadius`/`environmentMap`/`environmentIntensity`、プリセットの AO/環境マップ制御、Frame 定数 320 float、ルートシグネチャ v7（t7..t11・s2） | コア完了（ビルド/playtest ALL OK・validate --strict PASS・GPU エラー 0・50/75%/MSAA なし/リサイズ確認・前後画像・bench_1k p95 1.374 ms ≤ 6.9 ms） |
| **Sprint 32（随時）** | スキンメッシュアニメーション：glTF の `JOINTS_0`/`WEIGHTS_0`・`skins`・ノード階層・`animations`（LINEAR/STEP）読み込み、エンティティ `"anim": {clip, loop, speed, start}` の parse/save/validate/Studio、シミュレーション時刻駆動の CPU スキニング（頂点アップロードリング＋レガシー描画経路、シェーダ/PSO/静的経路は不変）、`humanoid.glb` の `Idle`/`Walk` 再生 | コア完了（ビルド/playtest ALL OK・validate --strict PASS・移植性ガード OK・Walk/Idle/バインドポーズ/ループ/速度/開始オフセット/再実行/セーブ再開のスクショと image-diff 確認） |
| **Sprint 33（随時）** | アニメーションクリップの実行時切替とクロスフェード：フローイベント `action: "anim"`＋`clip`、エンティティ `anim.fade`（0..10 秒）、`Entity::animClip` ランタイム上書き、2 クリップのローカル TRS ブレンド（移動・スケール線形／回転 slerp）CPU スキニング、`animOverrides` セーブ復元、validate のクリップ・ターゲット・fade 検査、Studio fade 欄 | コア完了（ビルド/playtest ALL OK・validate --strict PASS・移植性ガード OK・Idle→Walk フェード途中のスクショ・image-diff・セーブ再開一致を確認） |


### シーン遷移（`flow.nextScene` / `flow.nextDelay`）

- **スキーマ**: `"flow": { "nextScene": "scenes/next.json", "nextDelay": 1.5 }`。`nextScene` は省略可の文字列（空・未指定 = 遷移しない）、`nextDelay` は省略可の秒数（0..60、既定 1.0）。型違い・範囲外は `loadScene` がキー名付きエラー（`scene: 'flow.nextScene' must be a string` / `scene: 'flow.nextDelay' must be in 0..60 seconds`）。`saveScene` は `titleScreen` → `nextScene` → `nextDelay`（既定以外のみ）→ `events` の順で `flow` に出力します。
- **解決順**: `nextScene` が絶対パスならそのまま。相対パスは **現在のシーンファイルのディレクトリ → プロジェクトルート** の順に探します。ここでのプロジェクトルートは、現在のシーンが `scenes/` フォルダ内ならその親、それ以外はカレントディレクトリです（`validate` / MCP も同じ規則）。`validate` は `flow.nextScene` のファイル存在を error（キー名付き）、`nextDelay` の範囲を error、`nextScene` なしの `nextDelay` を warning にします。
- **決定論（`Game`）**: `Game::step` のクリア判定後に、`cleared` かつ `nextScene` が非空で `framesSinceClear >= round(nextDelay * 60)` になった時点で一度だけ遷移リクエストを立てます（`Game::takeSceneTransitionRequest()` が true を返して消費。固定ステップの `kFixedHz=60` のみ使用し実時間・乱数は不使用）。`nextDelay: 0` ならクリアしたステップで即リクエスト、既定 1.0 ならクリアの 60 フレーム後。`nextScene` が無いシーンではリクエストは発生せず、既存の `stateHash`（collector: `f3dd4c07d56f5920`・628 フレーム）は不変です。
- **セーブ／ロードとリセット**: 遷移リクエストの状態はセーブに含めず、`cleared` / `framesSinceClear` から再計算します。`reset()` は保留中のリクエストを破棄して最初から数え直します。しきい値前に保存したセーブは残りフレーム後に同じフレームで発火し、しきい値到達後（`framesSinceClear >= round(nextDelay*60)`）のクリア済み状態をロードすると次のステップでリクエストが再発火します。
- **手動プレイ（`play`）**: リクエストを消費すると、`nextScene` を解決して別インスタンスの `Game` に読み込んでから差し替え（失敗時は現在のシーンを維持）、描画設定（画質プロファイル適用後の `render`）・`preloadScene`・音声設定を更新し、BGM を次シーンの設定で停止→開始（`stopBgm(fade)` → `startBgm()`、次シーンに BGM が無ければ停止のみ）します。HUD/言語/ウィンドウはそのまま、`title` は次シーンの `titleScreen` に従い、遷移ログ `[transition] <old> -> <new> (<path>)` を出します。次シーンが見つからない・読み込みに失敗した場合は `[transition] ... staying in the current scene` をログしてクリア済みの現在シーンに留まります（クラッシュしません）。
- **未対応（このスライス）**: `watch` / `sim` は従来どおり単一シーン（クリア 45 フレーム後に終了する既存の意味を維持し、遷移リクエストは無視）。Studio の再生も遷移リクエストを消費せず単一シーンのまま（`nextScene` / `nextDelay` は読み書きで保持されますがインスペクター UI は未追加）。

### PBR マテリアルとライト（Sprint 7）

- **エンティティ**: `"metallic": 0..1`（既定 0＝誘電体）、`"roughness": 0..1`（既定 0.5）を追加。`color`（と `texture`）がベースカラー、`metallic` が 1 に近いほど拡散反射が減り環境反射が強くなります。値域外はロード時にエラー、`validate` でも検査します。glTF/GLB モデルはマテリアルの `metallicFactor` / `roughnessFactor` を使用します（エンティティの `metallic` / `roughness` は手続きメッシュ用）。
- **ローカルライト**: `render.lights` に最大 8 灯（`kMaxSceneLights`）の配列。`{ "type": "point" | "spot", "pos": [x,y,z], "color": [r,g,b], "intensity": 2.0, "range": 10.0 }`。`spot` はさらに `dir`（照射方向）、`innerConeDeg`（既定 25）・`outerConeDeg`（既定 40、`0 <= inner < outer <= 89`）を持ちます。減衰は `(1 - dist/range)^2`、spot はコーン内を `smoothstep` で減衰。太陽光（`sunDir`）はシャドウマップ付き、ローカルライトは現状シャドウ無しです。
- **シェーダ**: `shaders/basic.hlsl` の `PSMain`。GGX 法線分布・Smith 幾何項・Schlick Fresnel による Cook-Torrance スペキュラ＋金属度に応じた拡散反射。IBL は半球アンビエント（拡散）＋`ambient` から作る空/地面グラデーションの環境反射（ラフネスで減衰）。色は従来どおり `color`・`ambient`・ライト色を sRGB 風としてリニア化し、フォグ→ACES 風トーンマップ→ガンマの順で出力します。
- **シーン例**: `collector.json` の `render.lights` に暖色ポイント・寒色ポイント・白スポットの 3 灯、柱/結晶/クリスタル/床/木箱/自機に `metallic` / `roughness` を設定しています。
- **制限**: 影は太陽光の 1 方向のみ（Sprint 28 で最大 4 カスケードのカスケードシャドウに対応、詳細は「影：カスケードシャドウ（Sprint 28）」）、ローカルライトは最大 8 灯（超過は `validate` が error、描画は先頭 8 灯）、ライトごとの影は未対応です。

### 法線マップ・ORM テクスチャ（Sprint 8）

- **エンティティ**: `"normalTexture": "assets/textures/crate_normal.png"` と `"ormTexture": "assets/textures/crate_orm.png"` を任意で追加（手続きメッシュ用）。パスは cwd → exe 隣の順で解決し、WIC で BGRA デコードしてキャッシュします（ホットリロードは mtime 監視）。存在しない・PNG でない場合は `validate` が error、実行時は既定値へフォールバックします（法線はフラット、ORM は AO=1/roughness=1/metallic=0、警告を `takeAssetMessages()` に記録）。
- **法線マップ**: RGB を `*2-1` して接空間法線として解釈し、`worldPos` と `uv` のスクリーン微分から接ベクトル T / 従ベクトル B を生成して `normalize(T*x + B*y + N*z)` に変換（頂点タンジェント不要）。OpenGL 形式ではなく DirectX 形式（緑=+V 方向）を想定しています。
- **ORM マップ**: チャンネルは **R=AO / G=roughness / B=metallic**。指定したエンティティでは `metallic` / `roughness` のスカラー値より ORM を優先し、AO はアンビエント拡散と IBL スペキュラ（間接光）に乗算します。直接光（太陽・ローカルライト）は AO の影響を受けません。
- **シェーダ/ルートシグネチャ**: テクスチャレジスタ `t0`（ベース）・`t1`（シャドウ）に加え、`t3`（法線マップ）・`t4`（ORM）を追加。ルートシグネチャは descriptor table 4 本（param4..7）になりました。b2 の `gMaterial = (metallic, roughness, hasNormalMap, hasOrmMap)` でサンプリング有無を切り替えます。既定テクスチャは初期化時に SRV ヒープへ 1×1 で作成します。
- **デモ**: `crate_01` / `crate_02` に `crate_normal.png` / `crate_orm.png` を設定。`crate.png` の輝度からプランクの溝を法線に、彩度の低い金属バー・ビスを metallic にする ORM を生成しています（`assets/textures/crate_{normal,orm}.png`）。
- **glTF/GLB マップ（Sprint 15）**: モデルのマテリアルから `normalTexture`（緑チャネルは glTF の +Y 規約に合わせてシェーダ内で反転）と `metallicRoughnessTexture`（G=roughness / B=metallic。R は `occlusionTexture` が同じ画像を指すときだけ AO として使用）を読み込み、モデル描画でも法線マップ・ORM を適用します。テクスチャは GLB 埋め込み・data URI・外部画像に対応。`occlusionTexture` 単独の指定は未使用です（メタリック/ラフネステクスチャに AO が同梱されている ORM 前提）。glTF の metallic/roughness 係数はテクスチャがある場合 ORM 値で上書きされます（乗算ではなく置換）。一時的なデータ URI 埋め込み glTF（木箱テクスチャ＋法線＋ORM）で読み込み・描画を確認済みです。

### テクスチャと法線（Sprint 25）

- **ミップマップ**: すべてのテクスチャ（手続きメッシュ用 PNG と glTF の埋め込み/外部画像）で 1x1 までのフルミップチェーンを CPU で生成し、`GetCopyableFootprints` でサブリソースを一括アップロードします。ベースカラーは 2.2 ガンマでリニア化して 2×2 平均し、ガンマに戻して保存（シェーダの `toLinear` と一致）。法線マップは縮小後にベクトルを再正規化（ゼロ長は (0,0,1)）。ORM はチャンネルをそのまま平均します。テクスチャの用途は手続きメッシュでは `texture` / `normalTexture` / `ormTexture`、glTF ではプリミティブからの参照（baseColor / normal / ORM）で判定します。
- **異方性フィルタ**: `render.anisotropy`（整数 1..16、既定 8、既定値以外のみ `saveScene` が出力）。1 はトリリニア、2..16 は `D3D12_FILTER_ANISOTROPIC` で `MaxAnisotropy` にその値を使用。`s0` は静的サンプラから SAMPLER ヒープの記述子テーブル（ルートシグネチャ param10、16 スロット）に移し、`record()` が毎フレーム選びます。範囲外・非整数はロード時エラーと `validate` error。Studio のレンダー設定にスライダーがあります。
- **法線の逆転置変換**: `basic.hlsl` の `transformNormal()` がモデル行列の 3×3 線形部の余因子から `A^{-1}` を求め、法線を `n' = n * A^{-T}` として変換します。`VSMain`（通常・インスタンス・glTF・半透明の共通 VS）と `ShadowVSMain`（ワールド空間での法線押し出し）の両方で使用。行列式がほぼ 0 の倍率（X/Y/Z のいずれかが 0 など）や NaN/Inf は元の法線（正規化、ゼロなら +Y）へフォールバックするので NaN を出しません。法線マップのサンプル値も正規化してから TBN に適用します。
- **計測**: ミップ生成の CPU 時間は `[assets] preload ... (mip generation ...)` と bench レポートの `mipGenMs` で確認できます。collector / bench_1k / bench_5k で 10 回交互計測した中央値は、`preloadScene` がミップなし 22.95 / 22.90 / 22.80 ms → ミップあり 24.94 / 24.43 / 24.71 ms（+1.98 / +1.53 / +1.91 ms、うちミップ生成 2.07 / 2.08 / 2.10 ms）。生成データは `crate.png`（9 レベル）で L1 平均がリニア空間縮小と一致、`crate_normal.png` は各レベルの平均ノルム長 0.99986〜1.00095、`crate_orm.png` はチャンネル平均と一致することを集計で確認しました。
- **比較画像**: `reports/compare/sprint25/`（git 対象外）に `before_*.png` / `after_*.png` を保存しています（collector、bench_1k、近/遠の編み目床・木箱と XYZ 倍率の違う球・倍率 0・非一様スケール glTF を含む比較シーン）。`image-diff` の平均差は、法線修正後に `after` を再撮影して比較した値で collector 0.034、bench_1k 7.325（主に非一様スケール物の法線修正）、比較シーン 0.787。
- **制限**: ミップは CPU 縮小のため巨大テクスチャの読み込みは遅くなります（4096² 以上は未検証）。法線マップのミップ境界は GPU のトライリニア/異方性補間後に再正規化しない（ピクセルシェーダで最終 `n` は正規化）。glTF のテクスチャが複数用途で共有される場合は法線 > ORM > ベースカラーの順で 1 種類として扱います。

### HDR 描画（Sprint 26）

- **HDR シーンターゲット**: メイン 3D パス（空・不透明・半透明・加算パーティクル）を `R16G16B16A16_FLOAT` の `sceneColorMsaa_`（4x MSAA 対応時）または `sceneColor_`（1x）にリニア放射輝度で描画します。シェーダ（`PSMain` / `SkyPSMain` / `ParticlePSMain`）は中間段階で `grade()` / `toneMap()` / `saturate()` による最終色変換を行わず、発光も `saturate` せずリニアへ変換します。4x MSAA の対応判定は HDR 色形式（`R16G16B16A16_FLOAT`）と深度形式（`D24_UNORM_S8_UINT`）の両方で行い、非対応なら 1x にフォールバックします。標準の `ResolveSubresource` はリニア空間で 4 サンプルを平均するため、明るい輪郭のギザギザは目立たず、重み付け解決は入れていません。
- **最終順序**: **HDR シーン → ブルーム → 露出・トーンマップ・ガンマ・彩度・コントラスト → FXAA → HUD**。`record()` は `sceneColor_` を MSAA 解決 → `bloomPrefilterPso_`（ソフトニー付き輝度しきい値＋4 タップ）で半分の解像度へ → `bloomDownPso_`（13 タップ）で 1/4〜1/64 の 6 段へ段階的縮小 → `bloomUpPso_`（3×3 テント、`ONE + ONE` 加算ブレンド）で逆順に拡大して合成します。`TonemapPSMain` が HDR シーンとブルームを合成し、露出 → ACES 風トーンマップ → ガンマ → 彩度（Rec.709 ルーマ）→ コントラスト（表示空間 0.5 中心）を適用して `ldrTarget_`（`B8G8R8A8_UNORM`）へ書きます。**8bit 化はこのトーンマップパスだけ**です。`FxaaPSMain` が `ldrTarget_` に FXAA（FXAA 3.11 簡易版、±8 テクセル・2/4 タップ）を掛けて `offscreen_` へ出力し、HUD はその上に描画されます。`bloom <= 0` のときはブルーム段を省略し、トーンマップはブルームを参照しません。
- **発光強度**: エンティティ JSON に省略可能な `"emissiveIntensity"`（0..20、既定 1）を追加。シェーダは `toLinear(max(emissive.rgb, 0)) * (kEmissiveGain * emissiveIntensity)` を使い、1 より大きい値を HDR ブルームへ渡します。インスタンスデータは `float4 extra`（x = emissiveIntensity）を追加して 112 バイトストライドになり、レガシー描画は b2 の `gExtra.y` を使います。`scene.cpp` の load/save、`validate.cpp` の範囲検査、Studio インスペクターのスライダーを追加しました。
- **パラメータ既定値**: `render.bloom = 0.25`（0..3）、`render.bloomThreshold = 0.85`（0..1.5、露出前のリニア HDR 輝度しきい値）。旧 LDR 単一パスの見た目に近い控えめな値として選び、`collector.json` も同じ値に更新しました。`exposure`/`saturation`/`contrast` の意味と範囲は変わりません。
- **バインディング / 計測**: ポスト専用ルートシグネチャは `b5` ルート定数 16 dword（texelX, texelY, bloomStrength, bloomThreshold, fxaa, exposure, saturation, contrast, upWeight, 予備）＋ `t5` / `t6` の SRV テーブル 2 本 ＋ 静的サンプラ `s5`。`postSrvHeap_` は 8 記述子（`sceneColor_`・ブルーム 6 段・`ldrTarget_`）、RTV ヒープは 9 個（`offscreen_`・HDR シーン・`ldrTarget_`・ブルーム 6 段）。`postPso_` を 5 本（`bloomPrefilterPso_` / `bloomDownPso_` / `bloomUpPso_` / `tonemapPso_` / `fxaaPso_`）に分割しました。GPU タイムスタンプは Sprint 29 で 22 個（11 パス × 開始/終了: `shadow` / `depth` / `ao` / `opaque` / `transparent` / `particle` / `resolve` / `bloom` / `tonemap` / `fxaa` / `hud`）に拡張し、bench レポートの `gpuMs` は同じパスキーと `total` を出力します。
- **比較画像**: `reports/compare/sprint26/`（git 対象外）に `before_*.png` / `after_*.png` を保存しました（`collector`、明るい結晶＝`emissiveIntensity` 3〜4.5、影の中、空、半透明、粒子）。Sprint 25 の法線正規化修正を取り込んだ後に、before は修正後の Sprint 25 exe、after はマージ後の exe で両方を撮り直しています。既定の collector は画面全体の平均輝度 27.73 → 29.92、彩度 0.451 → 0.452 で、白飛び・暗転・色抜けはありません。明るい結晶と粒子は HDR ブルームで明部だけが広がり、影・空・半透明は控えめな変化に収まっています（image-diff meanAbsDiff: crystal 11.40、particles 4.49、collector 2.36、transparent 1.22、sky 0.273、shadow 0.144）。
- **ベンチ（1920×1080・Release・600 frames・warmup 120・before/after 交互 5 回、中央値）**: frameMs p50 / p95 は collector 0.544→0.547 / 1.196→1.197 ms、bench_1k 0.703→0.723 / 1.197→1.191 ms、bench_5k 1.312→1.386 / 1.488→1.554 ms。p50 の最大/最小は変更前 1.05 / 1.02 / 1.00、変更後 1.05 / 1.01 / 1.01 で安定。増えた GPU 時間（p50）は `resolve` 約 0.045〜0.059 ms、`bloom` 約 0.050〜0.052 ms、`tonemap` 約 0.020 ms、`fxaa` 約 0.033〜0.037 ms（旧 `post` 0.146〜0.163 ms と比べ合計ほぼ同等）。HDR ターゲット化で `opaque` が +0.008〜+0.080 ms。描画命令数は 12 本増（collector 54.4→66.4、bench_1k 92→104、bench_5k 209→221、いずれも mean）。30 回すべて exit 0、`gpuErrors` 0、測直前/直後の nvidia-smi は GPU 使用率 0%（1 回のみ 1%）・VRAM 1876 MiB・他に GPU を使うゲーム等なし。
- **制限**: TAA・自動露出は未対応（SSAO と HDR 環境マップ IBL は Sprint 29、カスケードシャドウは Sprint 28 で対応）。ブルームは固定 6 段、MSAA 解決は標準のリニア平均、FXAA はトーンマップ後の LDR のみ。Studio のスライダー操作・保存の GUI 動作と RTX 4060 Ti 以外の実機は未確認です。

### 解像度と画質設定（Sprint 27）

- **ウィンドウ / フルスクリーン**: ランタイムのウィンドウはリサイズ可能（`WS_OVERLAPPEDWINDOW`、クライアントサイズは `WM_SIZE` に追従）。`--width/--height` で 720p〜4K（最大 7680×4320）のクライアントサイズを指定できます。`WM_GETMINMAXINFO` で最大トラッキングサイズを 8192² に緩めているので、1080p モニタでも 1440p/4K のウィンドウを作って画面外にはみ出したままレンダリングできます（モニタに収まるサイズの枠なしフルスクリーンは `F11` または `--fullscreen`、`F11` で元のウィンドウ位置・サイズ・スタイルへ戻ります）。最小化でクライアントサイズ 0×0 になっている間は描画をスキップし、復帰時にリサイズして描画を再開します。
- **画質プリセット**（`settings.json` の `quality`。既定 `high` = 4 カスケードシャドウ・AO・環境マップ対応を含む高画質設定。`--quality` で上書き可）:

| プリセット | 内部解像度の既定 | MSAA（要求。非対応は 1x） | FXAA | ブルーム | 異方性フィルタ | 影（カスケード数 × 解像度） | AO（SSAO） | HDR 環境マップ IBL |
|---|---|---|---|---|---|---|---|---|
| `low` | 50% | 1x | OFF | OFF | 1x（トリリニア） | 2 × 1024² | OFF | OFF |
| `medium` | 75% | 1x | シーン設定に従う（既定 ON） | ON・4 段（1/2〜1/16） | 4x | 3 × 2048² | ON（シーン設定） | シーン設定に従う（既定 OFF） |
| `high`（既定） | 100% | 4x | シーン設定に従う（既定 ON） | ON・6 段（1/2〜1/64）・シーンの強度/しきい値 | 8x | 4 × 2048² | ON（シーン設定） | シーン設定に従う（既定 OFF） |
| `ultra` | 100% | 4x | シーン設定に従う（既定 ON） | ON・6 段・シーンの強度/しきい値 | 16x | 4 × 4096² | ON（シーン設定） | シーン設定に従う（既定 OFF） |

  - `internalResolution`（50..100、キー省略時はプリセット既定）を指定すると 3D 内部解像度だけをプリセットから上書きできます。Studio の「設定」タブで画質プリセット・内部解像度・「フルスクリーンで起動」を編集して保存できます（Studio のビューポートプレビューは高画質相当のまま、ランタイム `play` に反映）。`watch` は `bench` と同じく `--quality` / `--internal-res` の指定が無ければ常に `high` / 100% に固定し、`settings.json` の画質設定には従いません（比較用スクリーンショットが Studio 側の画質変更で変わらないようにするため）。`play` は従来どおり `settings.json` の画質設定を読みます。
  - 異方性フィルタは、シーンが `render.anisotropy` を既定値 8 以外に指定している場合はシーン値を優先します（プリセットの異方性はシーン値が既定の 8 のときだけ適用）。
  - Sprint 29 の AO と環境マップもプリセットで制御します: `low` は `ao`・`environmentMap` を強制的に無効（AO なし・環境マップなし）、`medium`/`high`/`ultra` はシーン設定に従います（シーンの `render.ao` が既定 0.6、`render.environmentMap` が既定 false なので、環境マップを指定していない既存シーンは従来の手続き IBL のままです）。
  - **3D 内部解像度**: HDR の 3D 描画・MSAA・深度・ブルームは `round(出力サイズ × 内部解像度%)` でレンダリングし、トーンマップで出力解像度の `ldrTarget_` へアップスケール、FXAA は出力解像度で実行、HUD は常に出力解像度（`width × height`、UI スケールは高さ/720）で描画します。`watch --shots` の PNG は既定で 1280×720 のまま、内部解像度を下げてもファイルサイズ・解像度は出力解像度です。
  - **既定値の互換（Sprint 27 時点の記録）**: Sprint 28 より前は、`quality=high`・`internalResolution=100`・影 2048²・ブルーム 6 段・異方性 8・MSAA 4x・FXAA/ブルームはシーン値という Sprint 26 と同じ条件だったため、Sprint 26 の collector watch 90 フレームの `final.png` と image-diff で meanAbsDiff 0.0000（0 px）の完全一致を確認しています（merge `67e7e24` より前）。`origin/feature/integrate-sprint21-26`（#25〜#33・#32 パーティクル強化を含む）の取り込み後は、#32 のパーティクル重力・抗力・フェード `(1-age/life)^2` により collector watch 90 の差分が meanAbsDiff 0.1375 / changed 0.204%（1882 px、bbox [824,238,1029,323] のパーティクル領域）となりました（#32 による意図した変化。パーティクル以外の描画条件は同一）。`watch` は `settings.json` の画質設定を読まず既定 `high` / 100%（`bench` と同じ）で、`play` は `settings.json` の `quality` / `internalResolution` を使用します。
- **カスケードシャドウによる見た目の変化（Sprint 28）**: `high` は Sprint 27 までの単一 2048² 影マップから 4 カスケード × 2048²＋比較サンプラ PCF に切り替わります。近景の影は精細かつ縁が柔らかくなり、画面外の物体（カメラの後ろの壁など）の影も見える範囲へ落ちるようになります（collector watch 90 の Sprint 27 exe との image-diff は meanAbsDiff 0.0172 / 3 px、影の縁のみの差）。詳細と検証結果は「影：カスケードシャドウ（Sprint 28）」を参照してください。
- **リサイズで作り直す解像度依存リソース（一覧）**:

| リソース | サイズ | 所有者 | リサイズ時 |
|---|---|---|---|
| `sceneColor_`（HDR 1x/RESOLVE 先） | 内部解像度 | SceneGpu | 解放→再作成（postSrv SRV 更新） |
| `sceneColorMsaa_`（HDR 4x MSAA、msaa>1 のとき） | 内部解像度 | SceneGpu | 解放→再作成 |
| `depth_`（D24_UNORM_S8_UINT、MSAA サンプル数一致） | 内部解像度 | SceneGpu | 解放→再作成（DSV 更新） |
| `depthLinear_`（Sprint 29: 1 サンプル深度プリパス、R32_TYPELESS / DSV D32_FLOAT / SRV R32_FLOAT） | 内部解像度 | SceneGpu | 解放→再作成（DSV5 / t10 SRV 更新） |
| `aoTarget_`（Sprint 29: ハーフ解像度 SSAO 可視率、R8_UNORM） | 内部解像度の 1/2 | SceneGpu | 解放→再作成（RTV9 / t11 SRV 更新） |
| `ldrTarget_`（トーンマップ後 8bit） | 出力解像度 | SceneGpu | 解放→再作成（RTV / postSrv SRV 更新） |
| `bloomMips_[0..5]`（HDR ブルーム各段 1/2〜1/64） | 内部解像度基準 | SceneGpu | 6 枚すべて解放→再作成（RTV / postSrv SRV 更新） |
| `offscreen_`（FXAA+HUD 最終出力） | 出力解像度 | SceneGpu | 解放→再作成（RTV0 / Studio ビューポート SRV 更新） |
| `backbuffers_[0..1]`（スワップチェーン） | 出力解像度 | Renderer | 両バッファのフェンス完了を待って `ResizeBuffers`→再取得 |
| `readback_`（スクリーンショット読み戻し） | 出力解像度（rowPitch 256B 境界） | Renderer | 解放→再作成 |

  作り直さないもの: 影マップ `shadowMap_`（Sprint 28: カスケード数（1..4）と解像度（1024²/2048²/4096²）は初期化時にプリセットで決まり、リサイズでは保持。`Texture2DArray` のスライスごとに DSV を持ち、描画・クリアはカスケードごとの単一スライス DSV で行う）、テクスチャ（`textures_` / SRV ヒープ）、glTF モデル（`models_` / VB・IB）、手続きメッシュ VB、HUD のグリフアトラスと頂点リング、シェーダ・PSO・ルートシグネチャ、サンプラヒープ、Frame/Instance/Timestamp バッファ、Sprint 29 の環境マップ（env/irradiance キューブと BRDF LUT、および srvHeap_ の予約記述子 4..23）、ディスクリプタヒープ本体（RTV/DSV/postSrv と Sprint 29 の t7..t11 予約 SRV の記述子だけを新しいリソースへ付け替え）。リサイズは `Renderer::resize()` が両バックバッファのフェンス完了を待ってから `ResizeBuffers` と `SceneGpu::resize()` を呼び、`SceneGpu::resize()` は上表の SceneGpu 分だけを解放・再作成します。GPU リソース数は `SceneGpu::liveResolutionResources()`（Sprint 29: msaa4 時 13、msaa1 時 12）で常に一定、`[resize]` ログに `resolutionResources=` / `creates=` / `releases=` を出力します。
- **マウス当たり判定**: `hudHitTest()` は現在のウィンドウクライアントサイズ（= 出力解像度）と高さ/720 スケールで判定するため、ウィンドウリサイズ・フルスクリーン・内部解像度変更後も HUD の見た目とクリック位置が一致します。
- **検証（Sprint 27）**: `watch --bot greedy --frames 700 --window-stress 120 --gpu-debug` で 120 回のリサイズ（+フルスクリーン由来 2 回）・最小化→復帰 2 回・フルスクリーン on/off 4 回を実行し、exit 0・PASS 9/9・`stateHash=f3dd4c07d56f5920`・stderr 空（GPU エラー 0）・全 `[resize]` 行で `resolutionResources=11` 一定（creates-releases=11）を確認。1080p ウィンドウで内部 50% にした `play` を外部から 1920×1080 へリサイズし、タイトルの「スタート」ボタンとポーズ中の「再開」ボタンのクリックがそれぞれ `[play] start (click)` / `[play] resumed (click)` になることを確認しました。1920×1080・2560×1440・3840×2160 の PNG 出力と、内部 50/75/100% の `[quality] internal=` ログ（960×540 / 1440×810 / 1920×1080 at 1080p）も確認済みです。
- **GPU 時間（1080p / 1440p / 4K × 内部解像度 50 / 75 / 100%）**: 以下の表は **保留（参考値）** です。初回計測直前の nvidia-smi 確認では他の GPU 使用プロセス（`League of Legends` / `LeagueClientUxRenderer`）が動作しており、指示どおり終了させずに 5 分おきに最大 30 分待ちましたが空きませんでした（待機中に `TFTClient-Win64-Shipping` が終了し `League of Legends` が開始）。merge 後にも再計測を試み、2026-12-25 19:01〜19:32 の 5 分おき最大 30 分の確認で `TFTClient-Win64-Shipping.exe` が GPU 使用中（GPU 使用率 32〜40%・VRAM 約 3.4GiB）のままだったため、終了させずに保留としました。そのため**性能の合否は未確認**です。下記は `bench --scene scenes\bench_1k.json --bot idle --frames 600 --warmup 120 --width W --height H --internal-res P`（Release・既定 high・debug layer なし、各 1 回、9 回すべて exit 0・gpuErrors 0）の参考値として記録します。nvidia-smi は各計測の直前・直後に取得し、GPU 使用率 15〜96%・VRAM 3313 MiB・他プロセスの GPU 使用中でした。

| 出力解像度 | 内部解像度 | 内部 3D 解像度 | gpuMs total p50 / p95 (ms) | frameMs p50 / p95 (ms) | opaque p50 | resolve p50 | bloom p50 | tonemap p50 | fxaa p50 |
|---|---|---|---|---|---|---|---|---|---|
| 1920×1080 | 50% | 960×540 | 0.276 / 0.296 | 0.444 / 0.939 | 0.117 | 0.013 | 0.024 | 0.019 | 0.035 |
| 1920×1080 | 75% | 1440×810 | 0.397 / 0.402 | 0.633 / 1.220 | 0.212 | 0.026 | 0.035 | 0.020 | 0.035 |
| 1920×1080 | 100% | 1920×1080 | 0.583 / 1.189 | 0.784 / 1.431 | 0.349 | 0.054 | 0.051 | 0.019 | 0.035 |
| 2560×1440 | 50% | 1280×720 | 0.387 / 0.391 | 0.607 / 1.165 | 0.175 | 0.020 | 0.030 | 0.033 | 0.059 |
| 2560×1440 | 75% | 1920×1080 | 0.626 / 1.212 | 0.846 / 1.473 | 0.353 | 0.054 | 0.051 | 0.034 | 0.060 |
| 2560×1440 | 100% | 2560×1440 | 1.006 / 1.775 | 1.293 / 2.073 | 0.612 | 0.123 | 0.086 | 0.035 | 0.060 |
| 3840×2160 | 50% | 1920×1080 | 0.757 / 1.342 | 1.199 / 1.968 | 0.352 | 0.055 | 0.051 | 0.073 | 0.150 |
| 3840×2160 | 75% | 2880×1620 | 1.592 / 2.314 | 2.186 / 2.683 | 0.806 | 0.163 | 0.118 | 0.096 | 0.153 |
| 3840×2160 | 100% | 3840×2160 | 3.245 / 3.688 | 3.507 / 4.217 | 1.809 | 0.279 | 0.200 | 0.144 | 0.150 |

  - 参考値の傾向: 内部解像度 50% で opaque が 100% の約 1/3〜1/2、bloom が約 1/2、resolve が約 1/4〜1/5 に減り、内部解像度の効果がパス別に出ています。shadow は全行 0.066 ms で不変（影マップは内部解像度に依存しない）。hud は計測上ほぼ 0.00 ms。draws は全行 104 で不変、`resolutionResources` は 11 でした。GPU が空いている状態での正式な再計測と性能合否は未確認です（再試行時も `TFTClient-Win64-Shipping.exe` が使用中で保留）。

### 影：カスケードシャドウ（Sprint 28）

- **構成**: 太陽光の影を最大 4 カスケードの `Texture2DArray`（`R32_TYPELESS`・DSV `D32_FLOAT` / SRV `R32_FLOAT`、1 スライス = 1 カスケード）に描画します。解像度と枚数は画質プリセットから決まり、`low` = 2 × 1024²、`medium` = 3 × 2048²、`high`（既定） = 4 × 2048²、`ultra` = 4 × 4096²。スライスごとに単一スライス DSV（DSV ヒープ slot 1..4）を作成し、描画・クリアはカスケードごとにその DSV をバインドして行います（アレイ DSV を 1 つだけ使うと slice 0 にしか書けないため）。`SceneGpuOptions{internalResolution, requestedMsaa, shadowMapSize, shadowCascades=4, bloomLevels}`、`SceneGpu::shadowCascades()`、`QualityProfile::shadowCascades` を追加しました。
- **分割と行列**: カメラの near 0.1〜far 250 を実用分割（`kShadowSplitLambda=0.65`、log と均等の混合）で分割し、4 枚時はカメラ視点深度で約 22.4 / 47.0 / 88.6 / 250 m です。ライトビューは太陽方向に固定距離 300 で置いた固定ビュー行列（カメラに依存しない）とし、各カスケードのカメラ部分視錐台（ブレンド用に手前の帯だけ前のスプリットより手前から開始）の 8 隅をライト空間へ射影して正方形オルソ範囲を求めます。範囲の中心を**影テクセル単位に丸め**（`floor(center/texel+0.5)*texel`）、テクセル格子をカメラ移動で揺らさないようにしました。ライト空間の奥行きは太陽側へ `kShadowCasterDepthMargin=150` 広げて画面外・カメラ後方の投射体も含めます。奥行きバイアスはワールド空間一定（0.16 m 相当）をカスケードの奥行き範囲で正規化して `cascadeBias[c]` に持たせ、`ShadowVSMain` の法線押し出し（0.04 × 0.6 = 0.024 m）と併用します。
- **境目のブレンド**: `PSMain` の `sampleShadow()` はカメラ前方（`gCamUp × gCamRight`）への視点深度でカスケードを選び、スプリット手前の幅（前カスケードの 15%、`kShadowBlendFraction=0.15`）で次カスケードと `smoothstep` 補間します。次カスケードの部分視錐台はその帯だけ手前まで含むので、両方の影マップが帯をカバーします。
- **比較サンプラ PCF**: 各カスケードで `gShadowMap.SampleCmpLevelZero(gShadowSampler, float3(uv, cascade), depth)`（`s1` 比較サンプラ、`LESS_EQUAL`、リニア、境界白）を 3×3 に取り、9 タップ平均を返します。Sprint 1 から宣言だけして未使用だった `s1` をここで使用するようになりました。`gShadowParams.y` は予約、x=1/影マップ解像度、z=法線オフセット、w=有効フラグです。
- **Frame 定数（256 float 全て使用）**: `FrameConstants` を `viewProj` → `lightViewProj[4]`（64 float）→ … → `sunColor` → `cascadeSplits[4]` / `cascadeParams[4]`（x=カスケード数、y=ブレンド幅） / `cascadeBias[4]` の順にし、合計ちょうど **256 float = 1024 バイト/スロット**（`kFrameCbFloats=256` のまま 64 float の倍数・256 バイト境界を維持）。`static_assert(sizeof(FrameConstants) == kFrameCbFloats * sizeof(float))` と 256 バイト境界の `static_assert` を置き、HLSL `cbuffer Frame` も同じ順序・同じ配列にそろえました。ルート CBV のスロット先頭は従来どおり 256 バイト境界です。
- **ルートシグネチャ / 描画**: param11 にルート定数 `b7`（4 dword = 有効カスケードのスライス番号 + 予備）を追加し、合計 49 DWORD（≤ 64）。`ShadowVSMain` は `gLightViewProj[gShadowCascade]` でクリップ位置を計算します。影パスは各カスケードごとに単一スライス DSV をクリア・バインドし、そのカスケードのライトフラスタムでカリングした投射体（インスタンスバッファは影領域を `4 × kInstanceCapacity` に拡張し、カスケードごとにサブ範囲を割り当て）を描画します。影パス以外の PSO（1x 深度専用）は変更ありません。使用量超過時は従来の個別描画へフォールバックします。
- **カスケードごとの影カリング**: 投射体（手続きメッシュ・glTF パート）を先に収集し、各カスケードのライト側オルソ 6 平面（`extractFrustumPlanes(cascadeVP[c])`）に対して境界球で判定します。画面外の物でも、そのカスケードのライト側範囲に入っていれば影を落とすので消えません（`kShadowCullMargin=0.05` で法線押し出し分をカバー）。`--no-cull` はカメラ側と全カスケードの影カリングを両方無効にします。`culledShadow` はカスケード×投射体の判定単位のため、4 カスケードでは単一影マップ時代より増えます（例: bench_5k mean 4543 → 8511）。
- **検証（実行済み・2026-12-25）**:
  - `tools\build.bat` OK / `tools\playtest.bat` ALL OK（greedy PASS 9/9・628 frames・`stateHash=f3dd4c07d56f5920`、決定論一致、idle FAIL）/ `validate --scene scenes\collector.json --strict` PASS（entities=26, errors=0, warnings=0）/ `tools\portability_check.bat` OK（80 files）。
  - `--gpu-debug` 付きで `watch --bot greedy --frames 700` は exit 0・PASS 9/9・hash 同一・stderr 空（GPU エラー 0）。`watch --frames 90` はプレイテスト不合格メッセージのみで GPU エラー 0。`--quality low/medium/high/ultra` の watch 90 はすべて GPU エラー 0（ログ: low `shadow=1024x1024 cascades=2`、medium `2048x2048 cascades=3`、high `2048x2048 cascades=4`、ultra `4096x4096 cascades=4`）。WARP `bench --frames 10 --gpu-debug` は exit 0・gpuErrors 0（Shadow アレイ経路も動作）、`play --gpu-debug` 3 秒生存・stderr 空、`AIEngineStudio.exe --gpu-debug` 5 秒生存・stderr 空。
  - **カリング ON/OFF の画像比較**（`--no-cull`、image-diff）: collector watch 700 = 0.0000（0 px）、offscreen_caster シーン（カメラの後ろ z=17 の高さ 18 の壁の影が見える床へ落ちる） = 0.0000（0 px）、bench_1k / bench_5k watch 30 = 各 0.0000（0 px）。`reports/compare/sprint28/before_offscreen_caster.png` / `after_offscreen_caster.png` で画面外の壁の影が残ることを目視確認しました。
  - **連続 30 枚のカメラ移動テスト**: 専用シーン（柱・ブロック・影の明確な床）で入力スクリプト `x=0.05`（0.35 m/s 相当でカメラが少しずつ移動）を 60 フレーム再生し、定速区間の連続 30 枚（frame_00030〜00059）を取得。影の縁を 1 行の輝度プロファイルからサブピクセル追跡すると、縁位置 651.678 → 642.611 px が滑らかに移動し、3 次多項式フィット残差 RMS 0.011 px・最大 0.022 px、フレーム間変化 -0.342〜-0.279 px/フレーム、2 次差分 RMS 0.033 px・最大 0.061 px、影の無い床の平均輝度は 109.11〜109.25（標準偏差 0.039）で安定。テクセルスナップによる揺れは検出されませんでした（画像は `reports/compare/sprint28/stab_seq/`、数値は `stability_stats.txt`）。
  - **カスケードの境目**: 影がスプリットを横切る `cascade_boundary` シーン（4 枚時スプリット 0 ≈ 画面 y319、スプリット 1 ≈ y97）で、境目をまたぐ影の床 25 列について y91〜y103 の平均輝度が 42.6〜44.6 と滑らか（境目での段差なし）、床中央値も 109.33/109.67 で一定。`analyze_seam.py` / `seam_stats.txt`。目視でも線は見えません。
  - **倍率 0.05〜3 の影の大きさ**: Sprint 25 の `reports/compare/sprint25/shadow_compare.json`（球・立方体・ひし形 × 倍率 0.05/0.1/0.42/1/3 と床）で撮影。before（Sprint 27 exe）との image-diff は meanAbsDiff 0.0963 / 906 px（0.098%、差は影の縁のみ）。影の位置・長さは倍率に比例し、0.05 の極小物は画面で 1〜2 px の物体に対し影も 1 px 程度、0.1 以上は形状が分かる影として確認（`reports/compare/sprint28/crop_after_shadow_scale.png` / `crop_after_tiny.png`）。
  - **変更前後画像**: `reports/compare/sprint28/`（git 対象外）に `before_<舞台>.png` / `after_<舞台>.png` を保存。`near`（近景の球・立方体・ひし形、meanAbsDiff 0.0644 / 1266 px・0.137%）、`far`（遠景 12 物体・20〜60m の影、0.1486 / 931 px・0.101%）、`diagonal_sun`（低い斜めの太陽による長い影、0.0805 / 810 px・0.088%）、`offscreen_caster`（0.0275 / 516 px）、`cascade_boundary`（0.0551 / 604 px）、`shadow_scale`（0.0963 / 906 px）、`collector`（0.0172 / 3 px）を収録。差分はすべて影の縁（PCF の柔らかさ・近景解像度）に集中し、配置・色・ゲーム状態は不変です。画像比較シーンと解析スクリプトも同じフォルダにあります。
  - **GPU 時間（増加分をパス別・1920×1080・Release・high・デバッグレイヤーなし・600 frames・warmup 120・before/after 交互 5 回の中央値）**: 測る直前と直後に毎回 `nvidia-smi` を確認し、GPU 使用率 0〜1%、VRAM 1996 MiB、他に GPU を使うプロセスなし（30 回すべて exit 0・gpuErrors 0、p50 最大/最小は変更前 1.099 / 1.025 / 1.004、変更後 1.046 / 1.020 / 1.030 で安定）。詳細 (`reports/compare/sprint28/bench_summary.txt`) の主な値:

| シーン | frameMs p50 / p95 (前→後) | gpuMs total p50 (前→後) | shadow p50 | opaque p50 | transparent | resolve / bloom / tonemap / fxaa / hud | draws mean |
|---|---|---|---|---|---|---|---|
| collector | 0.5423→0.6080 / 1.1801→1.1595 | 0.4035→0.4649 (+0.0614) | 0.0113→0.0481 (+0.0369) | 0.2396→0.2642 (+0.0246) | 0.0010→0.0010 | ほぼ ±0.0000〜±0.001 ms で不変 | 66.4→146.8 |
| bench_1k | 0.7227→0.9457 / 1.1653→1.2820 | 0.5786→0.7987 (+0.2202) | 0.0655→0.2263 (+0.1608) | 0.3482→0.4055 (+0.0573) | 0.0061→0.0072 (+0.0010) | bloom +0.0010、他は ±0.0010 以内 | 104→188 |
| bench_5k | 1.3828→2.2014 / 1.5497→2.4404 | 1.2288→2.0634 (+0.8346) | 0.2386→0.9810 (+0.7424) | 0.8120→0.9011 (+0.0891) | 0.0123→0.0133 (+0.0010) | resolve +0.0010、tonemap -0.0010、fxaa -0.0010 | 221→305 |

  増えた GPU 時間の主因は **影パス**（カスケード 4 枚の描画・各カスケードのカリングで shadow が collector +0.037 / 1k +0.161 / 5k +0.742 ms）と、**不透明パス**（`PSMain` の比較サンプラ PCF 3×3 と境目ブレンドの追加サンプリングで opaque が +0.025 / +0.057 / +0.089 ms）です。ポスト以降のパス（resolve / bloom / tonemap / fxaa / hud）はほぼ変化ありません。CPU 記録側はカスケードごとの投射体収集・インスタンス充填で cpuWorkMs p50 が collector 0.1187→0.1343、bench_1k 0.2089→0.3468、bench_5k 0.7064→1.6672 ms に増えますが、画面の描画命令数は影の 4 カスケード分（collector +80.4、1k +84、5k +84 本）増加します。
  - **画質プリセットの確認**: low/medium/high/ultra の collector watch 90 画像の high との image-diff は low 2.7515（7.090%、50% 内部解像度・FXAA OFF・MSAA1 を含む）、medium 1.4322（3.674%、75%・MSAA1 を含む）、ultra 0.0124（0 px、4096² 影）。負例・異常系は追加していませんが、`--quality` に不正値を渡す既存検証は従来どおりです。
- **制限・未確認**: カスケードは最大 4 枚固定（もっと増やす設定はなし）、ローカルライトの影は未対応のまま、`ultra` の 4096² × 4 枚（約 256 MB）は RTX 4060 Ti でのみ確認、他 GPU 実機は未確認。遠カスケードは広範囲を覆うため近景よりテクセルが粗くなります。Studio の GUI 操作・保存（画質プリセットは play のみ反映、プレビューは従来どおり high 相当）と、`watch` の 90 フレーム以外の長時間画質検証は未確認です。

### 環境光と遮蔽：深度プリパス・SSAO・HDR 環境マップ（Sprint 29）

- **構成**: 不透明ジオメトリを描く前に **1 サンプル深度の深度プリパス**（`depthLinear_`: `R32_TYPELESS` / DSV `D32_FLOAT` / SRV `R32_FLOAT`、DSV ヒープ slot 5）を実行し、その深度から**ハーフ解像度の SSAO**（`aoTarget_`: `R8_UNORM`、RTV ヒープ slot 9）を計算します。MSAA 有効時のメイン深度 `depth_`（4x、`TEXTURE2DMS`）は SRV として読めないため、SSAO 用には常に 1 サンプルの `depthLinear_` を作って使います。メイン 3D パスの MSAA 深度・深度クリア・描画は従来どおりです。プリパスはメイン不透明パスと同じカメラカリング済みの不透明グループ（手続きメッシュ・glTF・失敗モデルのフォールバック立方体）を 1 サンプル深度へ描きます。半透明メッシュ・加算パーティクル・空は深度プリパスに含めません。
- **SSAO（`SsaoPSMain`）**: フルスクリーン三角形（`PostVSMain`）で、`depthLinear_` を `Load` し、`gInvViewProj` でワールド位置を復元、隣接深度から法線（深度不連続では近い側の隣接ピクセルを使用）を求めます。法線周りの半球から 16 サンプル（コサイン分布・距離減衰・ノイズで回転）を射影し、単一サンプル深度と比較して遮蔽率を計算します。パラメータは `render.ao`（0..1、既定 **0.6**、0 で無効）、`render.aoRadius`（0.05..4、既定 **0.8**、ワールド単位）、固定バイアス 0.035 m。結果は可視率（1 = 遮蔽なし）として保存し、メインの `PSMain` がバイリニアでサンプリングします。
- **遮蔽の適用範囲**: SSAO は**環境光（レガシー IBL の半球アンビエント＋環境反射）または HDR 環境マップ IBL の拡散・スペキュラ**にだけ乗算します。太陽光・ローカルライトの直接光と発光（`emissive` / 加算パーティクル）には掛かりません。ORM テクスチャの AO（R チャネル）とも乗算で合成します。**半透明メッシュ・加算パーティクルは AO 対象外**です（インスタンスデータ `extra.y`、レガシー描画では b2 の `gExtra.z` を `aoEnable` として渡し、透明は 0）。既定値は控えめで、物体周囲の黒い縁・全体の暗転・金属の真っ黒/真っ白化は確認していません。
- **HDR 環境マップ IBL（素材なし・実行時生成）**: `render.environmentMap` が true のシーンだけで使います（既定 false。指定しないシーンは従来の手続き IBL のままで、同じ出力になります）。素材ファイルは追加せず、`fogColor`（空の地平線色）・`ambient`・`sunDir`（太陽の向き）・`sunColor`/`sunIntensity`（太陽の色と強さ）から CPU でプログラム生成します:
  - 可視空と同じグラデーション（地平線→天頂、太陽グロー）に、環境光の底上げと太陽色のグローを加えた放射輝度。
  - **スペキュラ用キューブ** 64²・5 ミップ（ミップ 1..4 は GGX 重要度サンプリング 32 本でラフネス別にプリフィルタ）、**拡散照射キューブ** 16²（コサイン重み半球 64 サンプル）、**BRDF LUT** 64² RG（split-sum、64 サンプル、シェーダと同じ Schlick-GGX 幾何項）。すべて `R16G16B16A16_FLOAT` でアップロードします。
  - **作り直し条件**: 空・太陽設定（`fogColor` / `ambient` / `sunDir` / `sunColor` / `sunIntensity`）のハッシュが変わったときだけ CPU 生成し、フレームスロットごとのキューブ記述子へアップロードします（スロットごとに 1 回、古いリソースは `retiredEnv_` としてフェンス完了後に解放）。設定が変わらない連続フレームでは再生成しません（bench レポートの `environmentBuilds` / `environmentUploads` / `environmentBuildMs`: collector で build 1 回・upload 4 回・build 約 26.4 ms、環境マップ無効の bench_1k/5k で build 0 回）。
  - **シェーダ**: `gIrradianceMap`（t8）で拡散照射、`gEnvMap`（t7、LOD = roughness × 4）＋ `gBrdfLut`（t9）で `prefiltered * (F0 * brdf.x + brdf.y)` のスペキュラを計算。`render.environmentIntensity`（0..4、既定 1）で拡散・スペキュラ両方をスケールします。AO はここでも乗算され、直接光・発光には掛かりません。
- **シーン JSON / 画質プリセット / Studio**:
  - `render.ao`（0..1、既定 0.6、0 で SSAO なし）、`render.aoRadius`（0.05..4、既定 0.8）、`render.environmentMap`（bool、既定 false）、`render.environmentIntensity`（0..4、既定 1）。既定値と異なる場合のみ `saveScene` が出力し、ロード時と `validate` で範囲・型を検査します。`collector.json` は `ao:0.6, aoRadius:0.8, environmentMap:true, environmentIntensity:1.0` を設定しています。
  - 画質プリセット（`QualityProfile::ao` / `environmentMap`）: `low` は常に AO なし・環境マップなし、`medium`/`high`/`ultra` はシーン設定に従います（環境マップはシーンが指定したときだけ動作）。README のプリセット表も更新しました。
  - Studio インスペクターの「レンダー設定」→「環境光と遮蔽 (Sprint 29)」に `ao` / `aoRadius` スライダー、`environmentMap` チェックボックス、`environmentIntensity` スライダーを追加しました（AlwaysClamp、変更は既存の `applySceneEdit` → 保存経路）。
- **Frame 定数 / ルートシグネチャ / デスクリプタ**:
  - `kFrameCbFloats` を 256 → **320 float（1280 バイト × 4 スロット）**に拡張（Sprint 28 の 256 float の後ろに `invViewProj` 16 float、`screenParams`（xy=1/内部解像度、zw=内部解像度）、`aoParams`（強度・半径・バイアス）、`envParams`（有効・強度）、36 float のパディングを追加。`static_assert(sizeof(FrameConstants) == kFrameCbFloats*sizeof(float))` と 256 バイト境界の検査は維持）。
  - ルートシグネチャ **v7（50 DWORD ≤ 64）**: param12 に連続 5 記述子のテーブル `t7..t11`（環境キューブ / 照射キューブ / BRDF LUT / 深度 / AO）を追加し、静的サンプラ `s2`（リニア・クランプ）を追加。D3D12 は同時に 1 つの CBV_SRV_UAV ヒープしかバインドできないため、このテーブルは専用ヒープではなく `srvHeap_` の予約インデックス 4..23（フレームスロットごとに 5 個 × 4 スロット）に置き、動的テクスチャは 24（`kDynamicSrvStart`）から割り当てています。既存の `srvHeap_` インデックス 0..3（影・白・フラット法線・中立 ORM）は不変です。
  - 新 PSO: `depthPrepassPso_`（`DepthVSMain`、DSV `D32_FLOAT`、RT なし・1x）と `ssaoPso_`（`PostVSMain` + `SsaoPSMain`、R8_UNORM、RT なし 1 枚）。GPU タイムスタンプは **22 個（11 パス × 2）**に増え、bench レポートの `gpuMs` に `depth` / `ao` が追加されました（`total` は 11 パスの合計）。bench レポートには `aoStrength` / `aoRadius` / `environmentMap` / `environmentIntensity` / `environmentBuilds` / `environmentUploads` / `environmentBuildMs` も追加、`[quality]` ログに `ao=scene|off env=scene|off` を追加しました。
- **検証（実行済み・2026-12-25）**:
  - `tools\build.bat` OK / `tools\playtest.bat` ALL OK（greedy PASS 9/9・628 frames・`stateHash=f3dd4c07d56f5920`、決定論一致、idle FAIL）/ `validate --scene scenes\collector.json --strict` PASS（entities=26, errors=0, warnings=0）/ `tools\portability_check.bat` OK（80 files）。
  - `--gpu-debug` 付き: `watch --bot greedy --frames 700` exit 0・PASS 9/9・hash 同一・stderr 空（GPU エラー 0）、`--frames 90` はプレイテスト不合格メッセージのみで stderr 空。**内部解像度 50%**（`--internal-res 50` → internal 640×360）と **75%**（960×540）の watch 90 はどちらも GPU エラー 0。**MSAA なし**の `--quality medium`（internal 75%・msaa=1・shadow 3 カスケード）の watch 700 は PASS 9/9・hash 同一・GPU エラー 0、`--quality low`（internal 50%・msaa=1・AO OFF・環境マップ OFF・FXAA/ブルーム OFF）の watch 90 も GPU エラー 0。`watch --bot greedy --frames 700 --window-stress 120 --gpu-debug` は 120 回リサイズ＋最小化復帰 2 回＋フルスクリーン切替 4 回を実行し、exit 0・PASS 9/9・hash 同一・stderr 空、全 `[resize]` 行で `resolutionResources=13`（creates-releases=13）。WARP の `bench --scene scenes\collector.json --frames 10 --warmup 0 --warp --gpu-debug` は exit 0・`gpuErrors=0`（`msaaSamples=4`、`environmentBuilds=1`）。`play --gpu-debug` 4 秒・`AIEngineStudio.exe --gpu-debug` 6 秒は生存し stderr 空。
  - 負例: `render.ao=1.5` / `aoRadius=0.01` / `environmentIntensity=5` / `environmentMap="yes"` はそれぞれロードエラーで exit 1（`scene: 'render.ao' must be in 0..1` など）。
  - **変更前後画像**: `reports/compare/sprint29/`（git 対象外）に `before_<舞台>.png` / `after_<舞台>.png` と `diff_*.json` / `diff_*.png` を保存。before は Sprint 28 先端の exe、after は本変更の exe（同一シーン・同フレーム）。`metal`（金属球 5 種の roughness 違い + 誘電体球 + 半透明ガラス）meanAbsDiff=2.0378 / 2.596%（23921 px、差分は球の反射）、`corners`（壁・床・木箱の角 + 金属球）4.2945 / 4.593%（42326 px）、`shadow`（高い箱の影の中の箱・球・金属球）2.2783 / 6.339%（58416 px）、`collector`（watch 90）1.1521 / 0.955%（8802 px）、`bench_1k` 0.1312 / 0.014%（133 px、主に AO の接触部）。平均輝度・彩度は metal 38.10→39.00 / 0.499→0.503、corners 59.07→62.77 / 0.432→0.429、shadow 36.68→38.29 / 0.476→0.479、collector 27.94→27.72 / 0.449→0.470 で、暗転・白飛び・脱色はありません。`corners` で環境マップ OFF との差は meanAbsDiff=4.3284（43379 px）で環境マップの寄与、AO のみ OFF との差は 0.0526（0 px、最大 14/255）と控えめ。環境光主体の検証シーン（太陽 0.2・ambient 0.85・AO 1.0・半径 2.0）では AO OFF との差が最大 42/255・3% のピクセルで 10/255 超となり、AO が角・接触部の環境光を減衰させることを確認しました。ガラス越し・半透明部に AO 由来の破綻は見られません。
  - **GPU 時間（1920×1080・Release・high・デバッグレイヤーなし・600 frames・warmup 120・before/after 交互 5 回の中央値）**: 各計測の直前に `nvidia-smi` で他プロセスを確認し、計測直後（自プロセス終了から 1.5 秒待ってサンプル窓が落ち着いた後）にも取得。全 30 回で GPU 使用率 0〜2%・VRAM 2005 MiB・他に GPU を使うゲーム等なし、exit 0・`gpuErrors` 0・stderr 空。frame p50 の最大/最小は変更前 collector 1.014 / bench_1k 1.033 / bench_5k 1.003、変更後 1.017 / 1.009 / 1.009 ですべて ≤ 1.033 で安定。詳細は `reports/compare/sprint29/bench_summary.txt`。

| シーン | frameMs p50 / p95 (前→後) | gpuMs total p50 (前→後) | depth p50 | ao p50 | opaque p50 | transparent | resolve / bloom / tonemap / fxaa / hud | draws mean |
|---|---|---|---|---|---|---|---|---|
| collector (env あり) | 0.6048→0.7764 / 1.1482→1.1814 | 0.4669→0.6420 (+0.1751) | 0→0.0133 (+0.0133) | 0→0.1659 (+0.1659) | 0.2662→0.2601 (-0.0061) | 0.0010→0.0010 | ほぼ不変（fxaa -0.001） | 146.8→170.7 (+23.9) |
| bench_1k | 0.9665→1.2172 / 1.2696→1.3741 | 0.7997→1.0639 (+0.2642) | 0→0.0850 (+0.0850) | 0→0.1812 (+0.1812) | 0.4065→0.3994 (-0.0072) | 0.0072→0.0072 | resolve +0.001、他 ±0.000〜0.001 | 188→222 (+34) |
| bench_5k | 2.1961→2.7233 / 2.4148→2.9731 | 2.0613→2.5846 (+0.5233) | 0→0.2796 (+0.2796) | 0→0.2171 (+0.2171) | 0.9001→0.9236 (+0.0236) | 0.0133→0.0154 (+0.0020) | ほぼ不変 | 305→339 (+34) |

  - 増えた GPU 時間は **深度プリパス**（depth p50: collector +0.013 / 1k +0.085 / 5k +0.280 ms）と **SSAO**（ao p50: +0.166 / +0.181 / +0.217 ms、ハーフ解像度 16 サンプル）。不透明パスは環境マップありの collector/1k で IBL 計算が軽くなり微減、環境マップなしの bench_5k では AO テクスチャのサンプル分 +0.024 ms。半透明・後段パスはほぼ変化ありません。cpuWorkMs p50 は collector 0.1307→0.1452、bench_1k 0.3390→0.3760、bench_5k 1.6301→1.7062 ms（SSAO 用深度プリパスの記録・描画命令 +23.9〜+34 本）。
  - **性能目標**: 画質 `high`・1920×1080 の `bench_1k` は frameMs **p95 中央値 1.3741 ms ≤ 6.9 ms** で**合格**（5 回それぞれ 1.3741 / 1.3475 / 1.4094 / 1.4727 / 1.3420 ms）。collector は 1.1814 ms、bench_5k は 2.9731 ms で、これも従来の仮目標内です。
- **未確認・制限**: Studio の新規 AO / 環境マップ UI の実際のドラッグ操作と保存は未確認（起動と `--gpu-debug` での生存のみ）。RTX 4060 Ti 以外の実機は未確認（WARP は collector bench 10 frames の煙テストのみ）。SSAO はハーフ解像度のため細い遮蔽物では輪郭がややぼやけます。環境マップは 64² 立方体・5 ミップの控えめな解像度で、外部 HDR 素材の読み込み・鏡面反射のレイトレース（SSR）・TAA・自動露出は未対応です。ローカルライトの影は引き続き未対応です。

### スキンメッシュアニメーション（Sprint 32）

- **シーン JSON**: エンティティに任意の `"anim": { "clip": "<クリップ名>", "loop": true|false, "speed": <倍率>, "start": <秒> }` を追加（`EntityDef::anim/animClip/animLoop/animSpeed/animStart`）。`clip` は必須の非空文字列、`loop` は既定 true、`speed` は既定 1.0（-10..10）、`start` は既定 0.0。`saveScene` は `clip` を常に、`loop:false`・`speed != 1`・`start != 0` のときだけ残りを出力します。`validate` は値域に加えてモデルを読み込み、`anim.clip` が存在しなければエラー（例: `anim.clip 'Nope' not found in model (clips: 'Idle', 'Walk')`）、スキンが無いモデルなら警告、`model` が無ければ警告を出します。Studio インスペクターには「アニメーション (anim)」ヘッダ（有効化・clip・loop・speed・start）を追加しました。
- **glTF ローダ（`gltf_loader.h/.cpp`）**: プリミティブごとに `JOINTS_0` / `WEIGHTS_0` を u8/u16/f32 から読み、重みを正規化して `GltfPrimitive::skin`（4 影響）に保持。`nodes`（親インデックス・名前・基本 TRS。行列ノードは分解）、`skins`（ジョイントのノード番号・逆バインド行列。列優先 16 float をそのまま行ベクトル規約として保持）、`animations`（名前・長さ・ translation/rotation/scale チャンネル、LINEAR/STEP、範囲外は端のキーを保持）を読み込みます。CUBICSPLINE と morph weights チャンネルはスキップします。スキン付きメッシュノードは glTF 仕様どおりノード変換を無視してスキンで変形します（静的モデルは従来どおり `cgltf_node_transform_world` の行列）。
- **シミュレーション / 決定論**: `DrawItem` に `anim` / `animClip` / `animClock`（`animStart + Game::time * animSpeed`）/ `animLoop` を追加し、`Game::buildDrawList` が `Game::time` から算出します（乱数・実時間なし）。`reset()` で `time=0` に戻れば再生も先頭に戻り、ポーズ中は `time` が止まるためポーズし、`saveStateJson` の `time` を `loadStateJson` で復元すれば同じクリップ位置から再開します。ループはクリップ長で剰余、非ループは `[0, 長さ]` にクランプします。
- **描画（CPU スキニング）**: `SceneGpu::record` がスキン付きモデルごとに基本 TRS ＋ クリップ（なければバインドポーズ）からジョイント行列（`inverseBind * jointWorld`、行ベクトル規約）を計算し、CPU で頂点位置・法線を変形して、フレームスロットごとの 1 MiB 永続マップ頂点リング（`skinnedVb_`、4 スロット）へ書き込みます。影（全カスケード）・深度プリパス（SSAO 用）・メイン不透明パスでは、既存の `gInstanceMode == 0` レガシー経路（`b1` モデル行列 = エンティティ行列、`b2`/`b3` マテリアル定数、`DrawIndexedInstanced(..., 1)`）で描画するため、シェーダ・PSO・ルートシグネチャ・インスタンスバッファ・静的モデルの経路は変更していません。影・SSAO・HDR ポスト・MSAA はそのまま適用されます。スキン付きインスタンスはカリングしません（常に描画）。スキニング用バッファが 1 フレーム 1 MiB を超えた分は警告付きでスキップします。頂点は `GltfVertex` 32 バイトのまま（ウェイトは CPU 側のみ）です。
- **未対応・制限**: クロスフェード・ブレンドツリー・IK・モーフターゲット・ルートモーション・GPU スキニングは未対応。スキン付きモデルのカリングは常時可視、1 フレームのスキニング頂点は 1 MiB まで。Skinned モデル内の非スキンインスタンス混在は想定外です。`CUBICSPLINE` チャンネルは無視します。`humanoid.glb`（15 ジョイント・8 プリミティブ・1044 三角形・`Idle` 2.0s / `Walk` 1.0s）で確認済みです。
- **検証（実行済み）**: 一時シーン（`scenes/collector.json` 派生、`%TEMP%` に保存・コミットなし）に `humanoid_walk`（`assets/models/humanoid.glb`, `anim: {clip:"Walk", loop:true}`）を置き、`watch --bot idle --frames 70 --shot-every 10` で撮影。キャラクターがライト・影付きで表示され、フレーム間で歩行ポーズが変化（`image-diff` で差分 bbox がキャラクター領域 `[713,281,780,433]` のみ）、ループ 1 周期後のフレーム 10 と最終フレーム 70 は差分 0 px、`Idle` は小さな上半身の動きのみ、`anim` 無しはバインドポーズ、`speed:2` のフレーム 10 と `speed:1` のフレーム 20 は差分 0 px、`start:0.25` のフレーム 5 と `start:0` のフレーム 20 は差分 0 px、同一実行 2 回のフレーム 20 は差分 0 px、`--save-state`（フレーム 30）→ `--load-save` 再開の最終フレーム 70 は無中断実行と差分 0 px を確認しました。

### アニメーション切替・クロスフェード（Sprint 33）

- **フローイベント `action: "anim"`**: `"flow": { "events": [ { "when": "time:1.0", "action": "anim", "target": "humanoid_walk", "clip": "Walk" } ] }` のように指定します（`when` は既存の条件すべてに対応）。`clip` は `action: "anim"` のとき必須の非空文字列で、他の action に付けるとロードエラー。`target` は `"anim"` ブロックと `model` を持つエンティティである必要があります。`loadScene` は `clip` の型・空文字・`anim` 以外への指定・`anim` での欠落をエラーにし、`validate` はさらにターゲットのモデルを読み込み、存在しないクリップを利用可能一覧付きでエラー（例: `anim target 'humanoid_walk' clip 'Nope' not found in model (clips: 'Idle', 'Walk')`）、`anim` ブロックやモデルが無いターゲットもエラーにします。
- **実行時の切替**: `Game::updateFlowEvents` が `action: "anim"` を処理すると、対象エンティティのランタイムクリップ `Entity::animClip` を `clip` に切り替えます。同じクリップなら何もしません（再トリガーで先頭に戻らない）。新クリップの時刻は切替時刻を起点に `anim.start + (time - 切替時刻) * anim.speed` で進みます（ループ・速度はシーン定義の設定を使用）。`reset()` でシーン定義の `clip`・先頭時刻に戻ります。
- **クロスフェード**: エンティティの `"anim"` に任意の `"fade": <秒>`（0..10、既定 0 = 即時切替）を追加（`EntityDef::animFade`、`kAnimFadeMax = 10`）。`fade > 0` のとき、切替前のクリップ（旧クリップは自前の時刻で進行を継続）と新クリップを `fade` 秒かけてクロスフェードします。`DrawItem` に `animPrevClip` / `animPrevClock` / `animBlend`（新クリップの重み 0..1）を追加し、`SceneGpu` が両クリップのローカル TRS ポーズを評価して、ノードごとに移動・スケールは線形補間、回転は slerp で合成してからジョイント行列・CPU スキニングを行います。シェーダ・PSO・ルートシグネチャは変更なし。フェード完了（`time >= fadeStart + fadeDur`）で旧クリップ状態を破棄します。
- **決定論とセーブ**: `anim.fade` は `saveScene` が 0 以外のときだけ保存し、`loadScene` と `validate` が範囲・型を検査します。`saveStateJson` は既定から変化したアニメ状態を `animOverrides: [{ id, clip, switch, prevClip?, prevSwitch?, fadeStart?, fadeDur? }]` として保存し、`loadStateJson` は `animOverrides` 未包含の旧セーブも互換のまま復元します。これによりフェード途中・切替後のどちらでセーブ／再開しても、無中断実行と同一の `Game::time`・フェード重み・ポーズになります。`stateHash` への影響はありません。
- **Studio**: 「アニメーション (anim)」インスペクターに「クロスフェード (fade 秒)」ドラッグ（0..10、`AlwaysClamp`）を追加しました。フローイベント自体のエディタは未追加で、JSON を直接編集します。
- **検証（実行済み）**: `humanoid.glb` の一時シーン（`anim: {clip:"Idle", loop:true, fade:0.25}` ＋ `time:1.0` で `action:"anim"`→`Walk`）を `watch --bot idle --frames 92 --shot-every 1` で撮影。フレーム 60 までは Idle 参照と 0 px、フレーム 61（切替ステップ、重み 0）は Idle 参照と 0 px、フレーム 67（中間）は Idle 参照と mean 0.0476 / 1138 px・Walk 相当（フレーム 6）と mean 0.0621 / 1608 px のどちらとも異なる中間ポーズ、フレーム 76 以降は Walk 参照（対応位相）と 0 px で一致しました。`fade: 0` ではフレーム 61 から即座に Walk（対応位相と 0 px）。`trigger:<id>:enter` 版でもフレーム 1 で切替・フレーム 16 以降 Walk 参照と 0 px。フレーム 67 で `--save-state` → `--load-save` 再開したフレーム 68 / 70 / 90 は無中断実行とそれぞれ 0 px、フレーム 90 で保存 → 120 まで再開も 0 px、`animOverrides` を除いた旧形式セーブは Idle に戻り Idle 参照と 0 px。負例（存在しない clip、`clip` 欠落、`clip` 空文字、`activate` への `clip`、`anim`/モデル無しターゲット、`fade` 範囲外・型違い）はすべてエラーで exit 1。build / `tools\playtest.bat` ALL OK（hash `f3dd4c07d56f5920`・628 フレーム）/ `validate --scene scenes\collector.json --strict` PASS / portability OK。

### ポストプロセス：FXAA・軽量ブルーム（Sprint 9）／MSAA 4x（Sprint 10）

- **MSAA 4x（Sprint 10、Sprint 26 で HDR 対応）**: メイン 3D パス（空＋メッシュ）を 4x MSAA の HDR `sceneColorMsaa_` に描画し、`ResolveSubresource` で 1x の HDR `sceneColor_` に解決してからポストパスへ渡します。RTV スロット 1 は MSAA 有効時 `sceneColorMsaa_`、1x フォールバック時は `sceneColor_` を指します。デプスは `D24_UNORM_S8_UINT` を 4x で作成し、DSV は `TEXTURE2DMS`。デバイスが HDR 色・深度の 4x MSAA に非対応の場合は自動的に 1x にフォールバックします（設定不要）。影パス・ポストパス・HUD は 1x のままです。
- **レンダーフロー**: メインカラーパス（空＋メッシュ）は HDR `sceneColor_` へ描画します。Sprint 26 の分割ポスト（ブルーム → トーンマップ → FXAA）を経て `offscreen_` に書き出し、HUD はその後に 2D パスで合成されるため、文字やボタンは FXAA/ブルーム/トーンマップの影響を受けません。
- **シーン JSON**: `render` に `"fxaa": true|false`（既定 true）、`"bloom": 0..3`（既定 0.25、0 で無効）、`"bloomThreshold": 0..1.5`（既定 0.85、露出前のリニア HDR 輝度しきい値）があります。既定値と異なる場合のみ `saveScene` が出力します。範囲外・型違いはロード時にエラー、`validate` でも検査します。
- **シェーダ**: `PostVSMain`（SV_VertexID のフルスクリーン三角形）と `BloomPrefilterPSMain` / `BloomDownPSMain` / `BloomUpPSMain` / `TonemapPSMain` / `FxaaPSMain`（`basic.hlsl` 末尾）。FXAA は 4 近傍＋中央の輝度からエッジ方向を求め、最大 ±8 テクセルで 2 タップ／4 タップのブレンドを行う簡易 FXAA 3.11 方式です（Sprint 9 の単一パス近似から、トーンマップ後の専用パスへ移行）。
- **バインディング**: ポスト専用ルートシグネチャ（param0 = ルート定数 `b5` 16 dword、param1 = `t5`、param2 = `t6`、静的サンプラ `s5` リニアクランプ）。`sceneColor_` / ブルーム / `ldrTarget_` の SRV は専用ヒープ `postSrvHeap_`（8 記述子）に置き、既存 SRV ヒープの index 割り当ては変えていません。RTV ヒープは 9 個です。
- **デモ**: `collector.json` は `"fxaa": true, "bloom": 0.25, "bloomThreshold": 0.85`。比較シーンと計測結果は「HDR 描画（Sprint 26）」を参照してください。
- **露出・グレーディング（Sprint 13、Sprint 26 でトーンマップパスへ移動）**: `render.exposure`（0.1..4、既定 1）、`render.saturation`（0..2、既定 1）、`render.contrast`（0.5..2、既定 1）。`tonemapGrade()` は `露出 → ACES 風トーンマップ → ガンマ → 彩度（Rec.709 ルーマ）→ コントラスト（表示空間の 0.5 中心）` の順で、Sprint 26 では `TonemapPSMain` から全画面へ 1 回だけ適用します。既定値と異なる場合のみ `saveScene` が出力、ロード時と `validate` で範囲検査。デモは `exposure:1.1, saturation:1.08, contrast:1.05`。
- **太陽色・強度（Sprint 18）**: `render.sunColor`（既定 `[1.0,0.93,0.80]`、0..4 のリニア乗算色）と `render.sunIntensity`（既定 3.0、0..20）を追加。Frame 定数 CB 末尾に `gSunColor`（rgb + 強度）を追加し、スロットを 192→256 float（1024B、ルート CBV の 256 バイト境界に合わせる）に拡張。`PSMain` の太陽放射は `sunColor * sunIntensity * shadow`。空の太陽グローは固定色のまま。Studio レンダー設定に太陽色ピッカーと強度スライダーを追加。デモは `sunColor:[1,0.9,0.78], sunIntensity:3.1`。
- **制限**: アンチエイリアスは FXAA＋4x MSAA のみ（SSAO/TAA なし）、ポストと MSAA は HUD の前まで。これらおよび MSAA の有無は Studio インスペクターの「レンダー設定」からも編集できます（Sprint 14）。MSAA の ON/OFF 切替は未対応（4x 対応デバイスでは常時 4x）。

### パーティクルエミッター（Sprint 11）

- **シーン JSON**: エンティティに `"emitter": { "rate": <毎秒>, "life": <秒>, "speed": <放射速度>, "size": <粒スケール>, "rise": <上昇速度>, "radius": <発生球半径> }` を追加。`rate > 0`・`life > 0`・`size > 0`・`speed >= 0`・`radius >= 0` をロード時と `validate` で検査（`rate*life > 512` は warning）。非アクティブなエンティティは放出しません。
- **シミュレーション**: `Game::updateParticles(dt)` が `Game::step` の固定ステップ内（フローイベント後・カメラ更新前）で、加算した放出量から粒を生成し、位置を積分、寿命切れを削除します。乱数は `particleRng_`（xorshift32、`scene.seed ^ 0x9E3779B9` で初期化）のみを使い、決定論的。最大 512 粒で打ち切り、放出量の端数は非アクティブ時に破棄します。
- **描画（Sprint 16 で加算合成ビルボード化）**: `buildDrawList` が粒を `sprite = true` の `DrawItem`（`mesh = plane`, スケール = 粒サイズ × 2.6）として追加。`SceneGpu` の不透明パスは `sprite` をスキップし、不透明描画後に専用の `particlePso_`（メインのルートシグネチャを共有、加算ブレンド `ONE + ONE`、深度テストあり・深度書き込みなし、MSAA 対応）で描画します。頂点シェーダ `ParticleVSMain` が `b1` の平行移動とスケールを使い、`gCamRight` / `gCamUp`（Frame 定数末尾、192/192 float）でカメラ向きの四角形に展開。ピクセルシェーダ `ParticlePSMain` は UV 中心からの距離で二乗のソフトグローを作り、`color` と `emissive` を加算合成します。影は落としません。
- **重力・抗力・フェード（Sprint 26）**: `emitter` に任意の `"gravity"`（-30..30 m/s²、既定 0）と `"drag"`（0..10 /秒、既定 0）を追加。`Game::updateParticles` が速度へ重力加速度と指数的な減衰（`v *= max(0, 1 - drag*dt)`）を適用します。描画では寿命に応じて色・発光を `(1 - age/life)^2` でフェードアウトさせ、粒が消える瞬間のポップを防止。`validate` が範囲を検査、Studio のパーティクル欄に重力・抗力スライダーを追加。デモの `motes_center` は `drag: 0.8`、`motes_warm` は `gravity: -0.12, drag: 0.5`。
- **状態**: 粒は演出用で `Game::saveStateJson` の対象外・`stateHash` にも影響しません。`reset()` で消去＆シード初期化。デモ `collector.json` に `motes_center`（青）・`motes_warm`（暖色）の 2 エミッターを追加（エンティティ数 25）。`watch --frames 90` のスクショで青い粒のクラスタと暖色の粒を確認済み。
- **制限**: 粒は加算合成のソフトな円形ビルボード（テクスチャなし・年齢で縮小しながらフェードアウト）。半透明テクスチャ／ソフトパーティクル／深度フェード／リボン／GPU パーティクルは未対応。パーティクル状態のセーブ／復元はしません。

### ステレオ定位（Sprint 12）

- **再生時パン**: `AudioEngine::playEvent(ev, listenerPos, listenerRight)` が、音源位置 − リスナー位置 の水平ベクトルをカメラの右ベクトル（`audioListenerRight(eye, target)` = forward を XZ に射影したものの右 90°）へ射影し、`-0.85..+0.85` のパン値に変換します。
- **XAudio2**: モノラルクリップ（`nChannels == 1`）かつマスターボイスが 2ch のとき、`IXAudio2Voice::SetOutputMatrix(master, 1, 2, matrix)` で左右ゲインを設定（中央 1/1、右へ寄るほど左を減衰、左へ寄るほど右を減衰）。ステレオクリップや 2ch 以外の出力では従来どおり距離減衰のみです。
- **呼び出し**: `main.cpp` の play / watch と `studio.cpp` の再生ループが `game.camera.eye/target` から右ベクトルを計算して渡します。音声のシミュレーション（`SoundEvent`・`soundEvents`・`stateHash`）は従来どおり位置と音量のみで不変です。
- **制限**: OGG 等の圧縮音源は未対応（WAV 16bit PCM のみ）。XAudio2 の出力マトリクスはモノラル→ステレオのみ有効で、ステレオ音源の回転・HRTF は未対応。難聴環境での自動テストはできません（ビルド・playtest・validate のみ確認）。

### 半透明メッシュ（Sprint 17）

- **シーン JSON**: エンティティに `"opacity": 0..1`（既定 1）を追加。1 未満の手続きメッシュは半透明として扱います。値域外はロード時エラー、`validate` でも error。glTF/GLB モデルに指定した場合は無視され warning になります（モデルは不透明のまま）。
- **描画**: 不透明パスと影パスは `opacity < 1` の項目をスキップし、不透明メッシュの後にカメラ距離の遠い順（バック・トゥ・フロント）で `transparentPso_` に切り替えて描画します。ブレンドは `SRC_ALPHA / INV_SRC_ALPHA`、深度テストは `LESS_EQUAL`、**深度書き込みなし**、MSAA の色ターゲットにそのまま描画されます。続くパーティクルの加算パス → MSAA 解決 → ポスト → HUD の順は変わりません。
- **シェーダ**: b2 ルート定数を 8 → **12 float** に拡張し（`Material` に `float4 gExtra` を追加）、`gExtra.x` を不透明度として `PSMain` が `float4(grade(color), opacity)` を返します。既存の不透明描画は 1.0 を渡します。
- **デモ**: `collector.json` に半透明の `glass_cube`（pos [2,1,4], scale 1.6、水色、roughness 0.12、opacity 0.35）を追加（エンティティ数 26）。`watch --frames 12` のスクショで背景のグリッドが透けるガラス調の立方体を確認済み。
- **制限**: 透過の並び替えはオブジェクト単位（メッシュ内の三角形ソートなし）、影は落とさない、屈折・フレネル反射・半透明テクスチャ・glTF の alphaMode は未対応です。粒子は専用の加算合成パスで別扱いです。

### Studio ライト編集（Sprint 19）

- レンダー設定の「ローカルライト (render.lights)」で、ポイントライトの追加（最大 8 灯）と各ライトの削除ができます。各ライトは折りたたみヘッダに種類・位置・強度を表示し、展開すると **種類（point / spot）・位置・色・強度・範囲**、spot の場合は **照射方向・内側/外側コーン角度** を編集できます（内側 < 外側になるよう自動調整）。
- 8 灯を超えた場合は赤い警告を表示（描画は先頭 8 灯、`validate` はエラー）。変更は既存の `changed` → `applySceneEdit` → 保存でシーン JSON の `render.lights` に反映されます。

### 初期回転 yawDeg（Sprint 20）

- エンティティの `transform` に `"yawDeg"`（度、既定 0）を追加。`Game::reset()` で `Entity::yaw = yawDeg * π/180` として初期化し、`motion.spin` がある場合はそこに加算されます。手続きメッシュ・glTF/GLB モデル・ライトの向きとは無関係に描画の Y 回転へ反映されます。
- `solid` の箱コライダーは軸平行のままなので、`yawDeg` が 360 の倍数でない場合は `validate` が warning を出します（描画と衝突がずれるため）。`player` の `yawDeg` は無視され warning になります。
- Studio インスペクターのトランスフォーム欄に「初期回転 (yawDeg)」スライダー（-180..180、AlwaysClamp）を追加。デモでは `robot` に `yawDeg: 24` を設定しています。

### フローからの効果音（Sprint 30）

- `flow.events` に `action: "sound"` を追加。`"sound": "<audio.sfx の名前>"` を指定すると、条件成立時に `target` エンティティの位置から SFX を 1 回再生イベントとして発行します（`trigger:` 条件なら発生のたび、それ以外は一度きり）。例: `{ "when": "trigger:robot:enter", "action": "sound", "target": "robot", "sound": "trigger" }`
- `Game::updateFlowEvents()` が `soundEvents` に `{name: sound, pos: target.pos, volume: 1.0}` を追加するだけで、`stateHash` や決定論には影響しません。ランタイム/Studio の既存の音声再生・ステレオ定位がそのまま適用されます。
- `validate` は `sound` 未指定を error、`audio.sfx` に未定義の名前を warning にします。`scene.cpp` は `sound` を parse/save します。デモ `collector.json` 自体にはイベントを追加していません（挙動を変えないため）。

### Studio 移動ギズモ（Sprint 31）

- 停止中（編集モード）でエンティティを選択すると、ビューポート上に **X（赤）/ Y（緑）/ Z（青）の移動ギズモ** を表示します。軸ハンドルをマウスで左ドラッグすると、そのワールド軸に沿って選択エンティティの `transform.pos` を移動できます（ドラッグ量はカメラ距離に応じたスクリーン投影から換算）。
- ギズモはエディタカメラ（停止中）のみ表示し、再生中は非表示です。ドラッグ中は `applySceneEdit` → `dirty` 更新され、保存でシーン JSON に反映されます。`showHud` の HUD プレビュー中もギズモは表示されます。
- ビューポート下部の操作ヒントに「左ドラッグ: 軸ギズモで移動」を追加。回転・スケールギズモは未対応です。

### エディタ GUI（`AIEngineStudio.exe`）

```bat
tools\studio.bat
:: または
build\bin\AIEngineStudio.exe [--scene <file>] [--gpu-debug] [--warp]
```

`tools\studio.bat` は `AIEngine/` に移動してから起動するので、`scenes/` `shaders/` `shots/` `reports/` が `AIEngine/` 内のものを直接使う。exe を直接起動した場合はカレント → exe 隣の順に解決する。

`--gpu-debug` はランタイムと同じく D3D12 デバッグレイヤーを有効にし、ERROR/CORRUPTION をコンソールと標準エラーへ出す（1 件でもあれば終了コード 1）。`--warp` で WARP を使う。起動ログに `GPU: <GPU名>  debugLayer=on|off` を出す。

#### レイアウト（UE / Unity のエディタを参考）

```
┌─────────────────────────────────────────────────────────────────────┐
│ ファイル  編集  ヘルプ                                  AIEngine Studio v0.1 │
├─────────────────────────────────────────────────────────────────────┤
│ シーン名   [▶ 再生/■ 停止] [|| 一時停止] [>| 1コマ進む] [リセット] 操作: 手動▾ │ [保存]
├───────────────┬─────────────────────────────────┬───────────────────┤
│ ヒエラルキー     │ ビューポート                        │ インスペクター        │
│ ・検索          │ ・エディタカメラ / ゲームカメラ切替       │ ・選択中エンティティの  │
│ ・追加/複製/削除  │ ・右ドラッグ回転 / 中ドラッグ平行移動 /     │   全コンポーネント調整  │
│ ・色スウォッチ     │   ホイールズーム / ダブルクリック注視     │ ・シーン設定          │
│ ・[P][C][D] 印   │ ・停止中=エディタカメラ、再生中=ゲームカメラ │   (カメラ/プレイヤー/  │
│               │                                 │   レンダー)          │
├───────────────┴─────────────────────────────────┴───────────────────┤
│ [コンテンツ] [プレイテスト] [リプレイ] [設定] [レビュー] [コンソール] [AIメモ] │
│  コンテンツ : scenes / shaders / shots / reports の一覧・プレビュー       │
│  プレイテスト : ボット選択 → ヘッドレス実行 → 合否チェック・イベント表      │
│  リプレイ : 入力の録画・リプレイ再生・コマ送りスクラブ・HUD/コライダー/デバッグ │
│  設定   : 音量・言語・キー割当・画質/内部解像度/フルスクリーン・セーブ/ロード │
│  レビュー : git status / diff --stat / 直近コミット（読み取り専用）         │
│  コンソール : 操作ログ・エラー（色分け）                                 │
│  AIメモ   : 気づいた点を書いて保存 → ai_notes.json に追記（AI が読む）     │
├─────────────────────────────────────────────────────────────────────┤
│ ● 停止中  フレーム 0 (0.00s)  収集 0/9  選択: player   AIEngine Studio 0.1 │
└─────────────────────────────────────────────────────────────────────┘
```

#### Studio の操作

| 場所 | 操作 | 内容 |
|---|---|---|
| ツールバー | **▶ 再生 / ■ 停止** | シミュレーション開始・停止（停止でシーン初期状態に戻る） |
| ツールバー | **|| 一時停止 / ▶ 再開** | 再生の一時停止・再開 |
| ツールバー | **>| 1コマ進む** | 一時停止中に 1 フレームだけ進める（Unity の Step） |
| ツールバー | **操作** | `手動`（ビューポート上で WASD / 矢印 / Space）または `ボット: greedy / idle / wander` |
| ツールバー | **保存 (Ctrl+S)** | インスペクターでの編集をシーン JSON に書き戻す（`*` が未保存マーク） |
| ビューポート（停止中） | 右ドラッグ / 中ドラッグ / ホイール / ダブルクリック | 回転 / 平行移動 / ズーム / 選択中のエンティティに注視 |
| ヒエラルキー | クリック / ダブルクリック / ＋追加・複製・削除 | 選択 / カメラ注視 / エンティティ操作（`player` は削除不可） |
| インスペクター | 各ウィジェット | メッシュ・位置・スケール・色・発光・グリッド床・物理（動く球/固体/トリガー）・コレクティブル・モーション・シーン設定（カメラ/プレイヤー/レンダー/サウンド/フロー）を即時反映 |
| コンテンツ | カテゴリ選択 → ファイル選択 | テキスト系はプレビュー表示、シーンは「このシーンを開く」で切替 |
| プレイテスト | ボット・最大フレーム → 自動プレイを実行 | 現在のシーン内容でヘッドレス実行し、合否・チェック・収集イベント・トリガー/接触/サウンド件数を表示。`reports/studio_playtest.json` に保存 |
| リプレイ | 録画開始/停止・読込・スライダー・前後ボタン・表示切替 | 入力の録画（`replays/studio_replay.json`）・リプレイ再生・任意フレームへの再計算スクラブ。「HUDを表示」「コライダーを表示」切替 |
| 設定 | 音量スライダー・言語・キー割当・画質プリセット・内部解像度(50..100%)・フルスクリーンで起動・スロット1セーブ/ロード | `settings.json` を即時反映＆自動保存（git 対象外）。言語を変えると HUD の `textKey` が切替。`saves/slot1.json` へ保存/一時停止状態で復元 |
| レビュー | 更新ボタン / 自動更新（180 フレームごと） | 現在のブランチ・変更ファイル・差分統計・直近コミットを表示（読み取り専用。コミット/PR は CLI / GitHub で行う） |
| ホットリロード | 外部変更の自動検知 | シーン JSON（20 フレームごと）、テクスチャ/モデル（mtime）、シェーダ `shaders/basic.hlsl`（20 フレームごとに `SceneGpu` を再初期化） |
| コンソール | 色付きログ | 起動・保存・ライブリロード・テスト結果・エラー |
| AIメモ | テキスト入力 → メモを保存 | `ai_notes.json` に追記（シーン・エンティティ・時刻つき）。AI への修正依頼に使う |

#### AI と人間の共編集（ホットリロード）

- Studio は 20 フレームごとにシーン JSON の更新時刻を確認し、**未保存の編集が無ければ自動で再読込**する。AI や他メンバーが JSON を書き換えると Studio に即反映され、コンソールに「外部変更を検知してシーンを再読込しました」と出る
- Studio 側に未保存の変更（`*`）がある間は外部変更を保留する（保存すると解消）。外部ファイルが壊れている場合はエラーをログに出し、次の変更まで再試行しない
- 保存は**同じスキーマ・同じキー順・6 桁有効数字**の読みやすい JSON で書き出す（元のシーンと diff が取りやすい）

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
  "events": [ { "orb": "orb_01", "frame": 38, "time": 0.6333 } ],
  "triggerEvents": [ { "entity": "robot", "phase": "enter", "frame": 79, "time": 1.3 } ],
  "contactEvents": [ { "entityA": "world", "entityB": "bouncer_03", "phase": "begin", "frame": 34, "time": 0.55 } ],
  "soundEvents": [ { "name": "collect", "pos": [ -6.5, 1.0, 6.5 ], "volume": 1.0 } ],
  "distanceTraveled": 65.91,
  "metrics": {
    "maxAbsX": 10.5, "maxAbsZ": 10.158, "minPlayerY": 0.5, "maxPlayerY": 0.5,
    "longestSlowStreakSeconds": 0.0, "finalPlayerPos": [ ... ], "stateHash": "f3dd4c07d56f5920"
  },
  "thresholds": { "stuckAfterSeconds": 2.5, "boundsEpsilon": 0.02, "groundEpsilon": 0.02 },
  "checks": [
    { "name": "all_collectibles_collected", "passed": true, "detail": "9/9 collected, cleared=true" }
  ]
}
```

`--log` の JSONL（1 行 1 JSON）の主なキー:
`frame`, `time`, `player [x,y,z]`, `vel [vx,vy,vz]`, `collected`, `total`, `cleared`, `nearestOrb`, `nearestDist`, `speed`, `input [x,z]`

### AI への依頼メモ（`ai_notes.json`）

Studio の「AIメモ」タブで保存すると、プロジェクトルート（`scenes/collector.json` があるフォルダ。`tools\studio.bat` から起動した場合は `AIEngine/ai_notes.json`）に以下の形式で追記される。AI はこれを読んで修正内容を判断する。`ai_notes.json` はローカルメモなのでコミットしない（`.gitignore` 済み）。

```json
{
  "notes": [
    {
      "id": "note_1797469800",
      "created": "2026-12-17 21:10:00",
      "scene": "scenes/collector.json",
      "entity": "player",
      "text": "自機の色をもう少し明るくして"
    }
  ]
}
```

---

## ディレクトリ構成

```
AIEngine/
├─ CMakeLists.txt
├─ README.md / AGENTS.md / llms.txt     ← 人間用・AI 用ドキュメント
├─ docs/studio.png                       ← Studio のスクリーンショット
├─ shaders/basic.hlsl                    ← HLSL（メッシュ/影/空・起動時コンパイル）
├─ scenes/collector.json                 ← デモシーン（テキスト JSON）
├─ assets/textures/crate.png             ← サンプルテクスチャ（木箱）
├─ assets/models/robot.glb               ← サンプル glTF モデル（Blender 4.5 で生成）
├─ assets/sounds/*.wav                   ← サンプル効果音・BGM（16bit PCM: collect/jump/clear/trigger/bgm）
├─ locales/ja.json / en.json             ← ローカライズ文字列テーブル（HUD の textKey 用）
├─ third_party/imgui/                    ← Dear ImGui（MIT、docking ブランチ 59cd7ca、必要ファイルのみ）
├─ third_party/cgltf/                    ← cgltf（MIT、glTF/GLB パーサの単一ヘッダ）
├─ third_party/JoltPhysics/              ← Jolt Physics 5.7.0（MIT、Jolt/ と Build/ のみ vendoring）
├─ tools/build.bat                       ← ビルド（ランタイム + Studio）
├─ tools/studio.bat                      ← Studio を AIEngine/ から起動
├─ tools/playtest.bat                    ← 自動テスト
├─ tools/watch_demo.bat                  ← 可視オートプレイをワンクリック実行
├─ tools/package.bat / package.ps1       ← 配布用 zip（dist/AIEngine-<ver>-win64.zip）を作成
├─ tools/portability_check.bat/.ps1      ← 開発 PC 依存（絶対パス・BOM・vendored 欠落）の検査
├─ ../.github/workflows/ci.yml           ← GitHub Actions CI（build / validate / playtest / replay 一致）
├─ src/
│  ├─ main.cpp                           ← ランタイム CLI・play/watch/sim ループ
│  ├─ studio.cpp                         ← AIEngine Studio（ImGui + D3D12 の GUI）
│  ├─ game.h/.cpp                        ← 決定論的シミュレーション（Game::step）。描画に非依存
│  ├─ bot.h/.cpp                         ← ボット（Bot）、計測・チェック（Playtest）、ヘッドレス実行ヘルパ
│  ├─ input.h/.cpp                       ← 入力スクリプト（録画/再生 JSON）・XInput ゲームパッド（動的ロード）
│  ├─ hud.h                              ← HUD ウィジェット定義・HudContext・HudFrameInput
│  ├─ font_atlas.h/.cpp                  ← GDI による日本語グリフアトラス（1024² RGBA、オンデマンド生成）
│  ├─ hud_gpu.h/.cpp                     ← HUD 2D 描画パス（HudVSMain/HudPSMain、アルファブレンド、頂点リング）
│  ├─ localization.h/.cpp                ← locales/<lang>.json の読み込みと tr()
│  ├─ audio.h/.cpp                       ← XAudio2 音声エンジン（WAV 読み込み・BGM フェード・3D 距離減衰）
│  ├─ settings.h/.cpp                    ← settings.json（音量・言語・キー割当）と VK 名変換
│  ├─ savegame.h/.cpp                    ← セーブファイル（saves/slot1.json）の書き出し・読み込み
│  ├─ validate.h/.cpp                    ← シーン検証（エンティティ・HUD・ロケール・WAV・アセット参照）
│  ├─ image_diff.h/.cpp                  ← スクリーンショット差分（meanAbsDiff / rmse / changed bbox）
│  ├─ gif.h/.cpp                         ← GIF89a/LZW 録画（RGB332 パレット・ループ・ダウンスケール）
│  ├─ crashlog.h/.cpp                    ← 未処理例外フィルタと reports/crash_*.txt 書き出し
│  ├─ steam_bridge.h/.cpp                ← Steamworks 動的ロードの差し込み口（steam_api64.dll 任意）
│  ├─ mcp_server.h/.cpp                  ← MCP サーバー（stdin/stdout JSON-RPC 2.0・5 ツール）
│  ├─ scene.h/.cpp                       ← scene JSON の読み込み・検証・書き出し（saveScene）
│  ├─ json.h/.cpp                        ← 最小 JSON パーサ/シリアライザ（キー順保持）
│  ├─ scene_gpu.h/.cpp                   ← D3D12 シーン描画（影・テクスチャ・モデル・空・HUD。ランタイムと Studio で共有）
│  ├─ gltf_loader.h/.cpp                 ← glTF/GLB 静的モデルの CPU ローダ（cgltf 使用）
│  ├─ physics.h/.cpp                     ← Jolt Physics ラッパー（剛体・キャラクター・レイキャスト）
│  ├─ renderer.h/.cpp                    ← ランタイム用レンダラ（スワップチェーン・Present・PNG 読み戻し）
│  ├─ platform_win32.h/.cpp              ← Win32 ウィンドウ・キーボード入力
│  ├─ png.h/.cpp                         ← WIC による PNG 保存
│  └─ vecmath.h                          ← ベクトル演算
├─ build/bin/AIEngine.exe                ← ランタイム（git 対象外）
├─ build/bin/AIEngineStudio.exe          ← Studio（git 対象外）
├─ reports/                              ← レポート/ログ（git 対象外）
├─ replays/                              ← Studio の録画入力スクリプト（git 対象外）
├─ saves/                                ← セーブファイル（git 対象外）
├─ settings.json                         ← ユーザー設定（git 対象外、無ければ既定値）
├─ dist/                                 ← tools\package.bat の配布物（git 対象外）
└─ shots/                                ← スクリーンショット（git 対象外）
```

## 設計のキモ（AI ファースト + 人間は GUI で最終調整）

1. **テキストが正本** — シーン・レポート・ログ・AI メモは JSON。差分レビューも AI の読み書きも簡単。Studio は独自のバイナリ形式を持たず、同じ JSON を読み書きするだけ
2. **同じコードで人間もボットもプレイ** — ボットは `InputState` を返すだけ。Studio の手動操作も同じ経路
3. **ヘッドレスの決定論的テスト** — `Game::step(InputState, 1/60)` は GPU もウィンドウも触らない。Studio のプレイテストタブも同じヘッドレス実行ヘルパを使う
4. **AI が自分の目で見る仕組み** — `watch --shots` がレンダリング結果を PNG に読み戻す。Studio 自身の画面も Win32 の `PrintWindow` で取得して AI が確認できる
5. **描画パスの共有** — `SceneGpu` がオフスクリーン RT に描画し、ランタイムはスワップチェーンへコピー、Studio は SRV としてビューポートに表示。表示とスクショの絵が一致する
6. **二つの窓** — AI は CLI / JSON、人間は Studio。互いの変更はライブリロードで溶け合う

## 3 人チーム + AI での進め方

- 各自の AI にはまず **`AGENTS.md`** と **`llms.txt`** を読ませる（このリポジトリの前提・規約・API を書いてある）
- 変更前後で必ず `tools\build.bat` と `tools\playtest.bat` を実行。Studio の見た目を変えたら、PrintWindow でスクショを取って確認する
- 人間は Studio で最終調整し、気づいた点は「AIメモ」に残す → AI が `ai_notes.json` を読んで修正
- 担当を分けやすい領域: ゲームロジック/シーン設計（`game.cpp`, `scenes/`）、描画・シェーダ（`scene_gpu.cpp`, `shaders/`）、Studio UI（`studio.cpp`）、テスト・ボット・ツール（`bot.cpp`, `main.cpp`, `tools/`）
- 外部ライブラリ追加・シーン仕様・CLI の変更は `llms.txt` と README を更新して共有する

## ロードマップ

| スプリント | 内容 | 状態 |
|---|---|---|
| **Phase 0** | ネイティブ D3D12 描画、テキストシーン、決定論的 60Hz、可視/ヘッドレス実行、ボット自動テスト、スクショ読み戻し、JSON レポート | 完了 |
| **Sprint 0** | 共通コアライブラリ化（`aie_core`）、`SceneGpu` 分離、**AIEngine Studio**（ヒエラルキー / ビューポート / インスペクター / 再生・停止・一時停止・1コマ送り / コンテンツ / プレイテストハブ / コンソール / AIメモ）、シーン書き出し、ライブリロード | 完了 |
| **Sprint 1** | 描画・アセットのコア：シャドウマップ（PCF）、PNG テクスチャ、glTF/GLB 静的モデル（cgltf）、グラデーション空（星・太陽グロー）、リニアライティング＋フィルミックトーンマップ＋ガンマ、サンプルアセット（木箱テクスチャ・Blender 製ロボット GLB）、Studio の PNG プレビュー・テクスチャ/モデルパス編集 | コア完了（スキニング/モーフ、PBR メタリック/IBL、SSAO/ブルーム/FXAA、パーティクル、可変解像度/フルスクリーン、インスタンシング/LOD、ギズモは次スプリント以降） |
| **Sprint 2** | 物理・ゲームプレイ全部：Jolt Physics、キャラクターコントローラ、レイキャスト・衝突イベント、カメラリグ、ゲームパッド・アクションマップ、状態機械・トリガー・タイマー・スポーン、シーン遷移、入力スクリプト録画/再生。Studio：コライダー可視化・編集、リプレイのコマ送り | コア完了（Jolt 統合・PhysicsWorld・キャラクターコントローラ・動く球/床/壁/固体箱コライダー・接触/トリガーイベント・カメラリグ4種＋壁補正＋シェイク・XInput ゲームパッド・入力スクリプト録画/再生・Studio コライダー可視化/リプレイタブ/インスペクター編集。汎用状態機械・タイマー・スポーン・シーン遷移、カプセル/メッシュコライダー、キーコンフィグ UI、ギズモは次スプリント以降） |
| **Sprint 3** | UI・音・セーブ全部：フォント/HUD（日本語）、UI キット、WAV/OGG・3D サウンド・BGM クロスフェード・ミキサー、ローカライズ、セーブ、設定、キーコンフィグ。Studio：音調整、UI プレビュー | コア完了（HUD 2D パス＋GDI 日本語アトラス＋JSON hud 定義、XAudio2 WAV 再生・BGM フェード/クロスフェード・3D 距離減衰・`soundEvents`、settings.json・音量/言語/キー割当・Studio 設定タブ、saves/slot1.json セーブ/復元・F5/F9・CLI `--load-save/--save-state`、ja/en ローカライズ、タイトル/ポーズ/クリアのフロー、60Hz 実時間ペーシング。OGG 音源、ボタン等のインタラクティブ UI、パンニングは次スプリント以降） |
| **Sprint 4** | 公開・AI ループ全部：MCP サーバー、ホットリロード完全版、デバッグオーバーレイ、動画/GIF 記録、シーン検証コマンド、CI、配布用パッケージング、クラッシュログ、Steamworks 差し込み口、AI レビュー＋画像比較。Studio：変更レビュー、承認待ちキュー | コア完了（`validate`・`image-diff`・`mcp`（5 ツール）・`--gif` 録画・F3 デバッグオーバーレイ・クラッシュレポート・Steamworks 動的ロード差し込み口・CI workflow・`tools\package.bat`・Studio シェーダーホットリロード/デバッグ情報/レビュータブ。動画（MP4/WebM）録画は GIF のみ、PR 承認待ちキューの直接連携は未実施） |
| **Sprint 5（随時）** | インタラクティブ UI：HUD の `button` ウィジェット（ホバー/押下/クリック・action 実行）、ランタイムのマウス入力（`Window` のクライアント座標・押下位置保持）、タイトル/ポーズ/クリア画面のボタン化。移植性ガード `tools\portability_check.bat` と CI ステップ | コア完了（button の start/pause/resume/restart/quit/save/load、`play` でのクリック動作を確認。Studio ビューポート内のボタンクリックは対象外＝ツールバー操作） |
| **Sprint 6（随時）** | 宣言的フローイベント：`flow.events`（`time:` / `frame:` / `collected:` / `trigger:<id>:enter|exit` / `cleared` → `activate` / `deactivate` / `spawn` + `at`）、初期非表示 `active:false`、セーブへのフロー状態保存 | コア完了（タイマー/トリガー/収集/クリアの各条件・validate 検査・セーブ再開一致を確認。`nextScene` によるシーン遷移・状態機械の明示的ステートは未実装） |
| **Sprint 7（随時）** | 表現力強化：PBR マテリアル（Cook-Torrance GGX・metallic/roughness・glTF 係数読み込み）、手続き IBL、最大 8 灯の point / spot ライト、`render.lights` と `metallic`/`roughness` の parse/save/validate、デモシーンへのライト配置 | コア完了（`watch` スクショで描画確認・`validate --strict` PASS・playtest ALL OK） |
| **Sprint 8（随時）** | マテリアルマップ：`normalTexture`（微分 TBN 接空間法線マップ）・`ormTexture`（R=AO/G=roughness/B=metallic）、既定フォールバックテクスチャ、ルートシグネチャに `t3`/`t4` テーブル追加、validate の PNG 検査、デモ木箱へ適応 | コア完了（`watch` スクショで金属バー/木目の差を確認・`validate --strict` PASS・playtest ALL OK） |
| **Sprint 9（随時）** | ポストプロセス：3D シーンを専用 `sceneColor_` に描画し、FXAA＋軽量ブルームのフルスクリーンパスを追加。`render.fxaa`/`bloom`/`bloomThreshold` の parse/save/validate、HUD はポスト後に合成 | コア完了（FXAA/ブルーム ON/OFF の image-diff で差を確認・`validate --strict` PASS・playtest ALL OK） |
| **Sprint 10（随時）** | MSAA 4x：3D シーンを 4x MSAA ターゲットへ描画し `ResolveSubresource` で `sceneColor_` へ解決。深度 4x、フォールバック 1x 自動判定、ポスト/HUD は 1x のまま、`shutdown` のリソース解放整理 | コア完了（Sprint 9 スクショとの image-diff で全オブジェクト輪郭に 1304 px の差を確認・`validate --strict` PASS・playtest ALL OK） |
| **Sprint 11（随時）** | 決定論的パーティクル：`emitter` コンポーネント（rate/life/speed/size/rise/radius）、`Game::updateParticles`（xorshift・固定ステップ）、ダイヤメッシュの `DrawItem` 追加、validate 検査、デモに青・暖色の 2 エミッター | コア完了（`watch --frames 90` スクショで粒を確認・`validate --strict` PASS・playtest ALL OK・hash 維持） |
| **Sprint 12（随時）** | 音のステレオ定位：`audioListenerRight`＋`playEvent` のパン値、XAudio2 `SetOutputMatrix`（モノラル→ステレオの左右ゲイン）、play/watch/Studio の呼び出し更新 | コア完了（ビルド・playtest・validate・移植性ガード OK。OGG/HRTF・実機聴感テストは未対応） |
| **Sprint 13（随時）** | 露出・カラーグレーディング：`render.exposure`/`saturation`/`contrast`、`grade()` を 露出→ACES→ガンマ→彩度→コントラスト に更新、Frame 定数に `gGrade`、validate 検査、デモ値設定 | コア完了（スクショで明るさ・彩度の変化を確認・ビルド/playtest/validate/移植性ガード OK） |
| **Sprint 14（随時）** | Studio インスペクター拡張：エンティティの `normalTexture`/`ormTexture` パス・`metallic`/`roughness` スライダー、`emitter` パラメータ（rate/life/speed/size/rise/radius）編集、レンダー設定に露出/彩度/コントラスト・FXAA・ブルーム強度/しきい値スライダーを追加 | コア完了（ビルド/playtest/validate/移植性ガード OK・Studio 起動確認） |
| **Sprint 15（随時）** | glTF マテリアルマップ：`normalTexture`（緑反転フラグを gColor.a で伝搬）と `metallicRoughnessTexture`（ORM として AO/roughness/metallic を適用）を読み込み、モデル描画で t3/t4 とフラグを設定 | コア完了（一時的な埋め込みテクスチャ glTF で読み込み・描画確認、playtest/validate/移植性ガード OK） |
| **Sprint 16（随時）** | 加算合成ビルボードパーティクル：`DrawItem::sprite`、`particlePso_`（加算ブレンド・深度テストのみ・MSAA 対応）、`ParticleVSMain`/`ParticlePSMain`、Frame 定数に `gCamRight`/`gCamUp`（192/192 float）、`buildDrawList` の粒を平面ビルボード化 | コア完了（`watch --frames 90` スクショで青色・暖色のソフトグローを確認・playtest/validate/移植性ガード OK） |
| **Sprint 17（随時）** | 半透明メッシュ：`opacity`、b2 を 12 float 化（`gExtra.x`）、`transparentPso_`（α ブレンド・深度書き込みなし・MSAA 対応）、奥から手前のソート、影スキップ、validate/Studio スライダー、デモ `glass_cube` | コア完了（`watch` スクショでガラス調の立方体を確認・playtest ALL OK・validate --strict PASS） |
| **Sprint 18（随時）** | 太陽色・強度：`render.sunColor` / `sunIntensity`、Frame 定数に `gSunColor`（256 float スロット）、`PSMain` の太陽放射へ反映、parse/save/validate、Studio スライダー、デモ値設定 | コア完了（`watch` スクショ確認・playtest ALL OK・validate --strict PASS・負例 sunIntensity=25 で exit 1） |
| **Sprint 19（随時）** | Studio ライト編集：`render.lights` の追加（最大 8 灯）・削除、種類 point/spot、位置・色・強度・範囲・照射方向・コーン角度の編集 UI、8 灯超過の警告 | コア完了（ビルド/playtest/validate/移植性ガード OK） |
| **Sprint 20（随時）** | 初期回転 `yawDeg`：`EntityDef::yawDeg` → `Entity::yaw` 初期化、`transform.yawDeg` の parse/save、validate の solid/player 警告、Studio トランスフォーム欄スライダー、デモ `robot` に 24° | コア完了（ビルド/playtest/validate --strict PASS/移植性ガード OK・`watch` スクショ確認） |
| **Sprint 26（随時）** | パーティクル強化：`emitter.gravity` / `emitter.drag`、寿命による色・発光のフェードアウト `(1-t)^2`、validate 範囲検査、Studio スライダー、デモ値設定 | コア完了（ビルド/playtest/validate --strict PASS/移植性ガード OK・負例 drag=20 で exit 1） |
| **Sprint 30（随時）** | フロー効果音：`flow.events` の `action: "sound"` と `sound` フィールド、target 位置からの `SoundEvent` 発行、parse/save、validate（未指定 error・未定義 SFX warning） | コア完了（一時シーンで `trigger:robot:enter` → `soundEvents` 2 件（組み込み1＋フロー1）を確認・hash 非影響・playtest/validate/移植性ガード OK） |
| **Sprint 28（随時）** | カスケードシャドウ：1〜4 枚の `Texture2DArray`、テクセルスナップ、比較サンプラ 3×3 PCF、境目ブレンド、カスケードごとのライト側カリング、プリセットの（カスケード数 × 解像度）対応、Frame 定数 256 float 全使用、ルートシグネチャ v6（b7） | コア完了（ビルド/playtest ALL OK・validate --strict PASS・GPU エラー 0・カリング ON/OFF 0 px・連続 30 枚の揺れ RMS 0.011 px・影の倍率比較・前後画像/ベンチ/8 章更新） |
| **Sprint 29（随時）** | 環境光と遮蔽：1 サンプル深度プリパス＋ハーフ解像度 SSAO（環境光・IBL のみに適用、半透明は対象外）、空・太陽設定から実行時生成する HDR 環境マップ IBL（GGX スペキュラ・拡散照射・BRDF LUT、素材追加なし）、`render.ao`/`aoRadius`/`environmentMap`/`environmentIntensity`、プリセットの AO/環境マップ制御、Frame 定数 320 float、ルートシグネチャ v7（t7..t11・s2） | コア完了（ビルド/playtest ALL OK・validate --strict PASS・GPU エラー 0・50/75%/MSAA なし/リサイズ確認・前後画像・bench_1k p95 1.374 ms ≤ 6.9 ms） |
| **Sprint 32（随時）** | スキンメッシュアニメーション：glTF の `JOINTS_0`/`WEIGHTS_0`・`skins`・ノード階層・`animations`（LINEAR/STEP）読み込み、エンティティ `"anim": {clip, loop, speed, start}` の parse/save/validate/Studio、シミュレーション時刻駆動の CPU スキニング（頂点アップロードリング＋レガシー描画経路、シェーダ/PSO/静的経路は不変）、`humanoid.glb` の `Idle`/`Walk` 再生 | コア完了（ビルド/playtest ALL OK・validate --strict PASS・移植性ガード OK・Walk/Idle/バインドポーズ/ループ/速度/開始オフセット/再実行/セーブ再開のスクショと image-diff 確認） |
| **Sprint 33（随時）** | アニメーションクリップの実行時切替とクロスフェード：フローイベント `action: "anim"`＋`clip`、エンティティ `anim.fade`（0..10 秒）、`Entity::animClip` ランタイム上書き、2 クリップのローカル TRS ブレンド（移動・スケール線形／回転 slerp）CPU スキニング、`animOverrides` セーブ復元、validate のクリップ・ターゲット・fade 検査、Studio fade 欄 | コア完了（ビルド/playtest ALL OK・validate --strict PASS・移植性ガード OK・Idle→Walk フェード途中のスクショ・image-diff・セーブ再開一致を確認） |
| **Sprint 35（随時）** | クリア後の次シーン遷移：`flow.nextScene` / `flow.nextDelay`（0..60 秒、既定 1.0）の parse/save/validate、`Game::takeSceneTransitionRequest()` による決定論的リクエスト、手動プレイ `play` での同ウィンドウ遷移（次シーン読み込み・描画/音声/BGM 更新・失敗時は現シーン維持） | コア完了（一時シーン A→B の `play` 遷移・欠落/不正シーンのエラー継続・`nextDelay` 0/既定/ルート解決を実機確認、決定論タイミング/セーブ再開/validate を一時ハーネスで確認。`watch` / `sim` / Studio 再生は単一シーンのまま） |
