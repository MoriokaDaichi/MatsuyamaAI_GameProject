# AGENTS.md — AI 開発者向けの作業規約（AIEngine）

このリポジトリは **AI が実装・調整・テストプレイの主担当** を行う前提で設計されている。
3 人のチームメンバーがそれぞれの AI（DeepSeek Flash など）で作業する。作業前にこのファイルと `llms.txt` を読むこと。

## プロジェクトの北極星
- **Windows ネイティブ（.exe） / C++20 / Direct3D 12 / 外部依存なし（Windows SDK のみ）**。Phase 0 は追加ライブラリ禁止。導入したいものはまず提案する。
- **GUI エディタは作らない**。人間はゲーム画面（実行中の .exe のウィンドウ）を見るだけ。データはすべてテキスト JSON。
- **AI が自分で実装し、起動し、スクリーンショットを見て、自動プレイテストで合否を判定できる** 状態を常に保つ。
- ゲーム内容はまだ相談中。エンジン側は特定のゲームに依存しない汎用コンポーネント（transform/render/body/collectible/motion/...）を保つ。

## 必ず守る不変条件
1. **決定論性**: `Game::step` に乱数・実時間・`rand()`・非決定的な入力を持ち込まない。同じシーン・同じ入力列なら必ず同じ `stateHash` になる。乱数が要る場合はシード付きの自前 LCG を `Bot` のように引数で渡す。
2. **ヘッドレス純度**: `game.*`, `bot.*`, `scene.*`, `json.*` は Windows/D3D12/ウィンドウ API に依存させない。`sim` は GPU なしで動くこと。
3. **ボットは人間と同じ入力経路**: ボットは `InputState` を返すだけ。`Game` の内部状態を直接書き換えない。チートや近道はテストの意味を壊す。
4. **データはテキスト JSON**: シーン・レポート・ログは JSON。読み込みエラーには「どのキーが」「何が悪いか」を必ず入れる（`scene.cpp` の流儀）。バイナリのシーンファイルやエディタ専用形式を作らない。
5. **表示とスクショの一致**: 画面表示もスクリーンショットも同じオフスクリーン RT を通る。`watch --shots` の PNG が実際の画面と一致する状態を保つ。
6. **後方互換な CLI**: 既存フラグを壊さない。変更・追加したら README と `llms.txt` を同じコミットで更新する。

## ビルドと検証（変更したら必ず実行）
```bat
cd AIEngine                         :: リポジトリ直下から
tools\build.bat                     :: ビルド → build\bin\AIEngine.exe（shaders/ scenes/ も exe 隣へコピー）
tools\playtest.bat                  :: 自動テスト（greedy PASS / 決定論一致 / idle FAIL）
build\bin\AIEngine.exe sim --bot greedy --report reports\t.json --log reports\t.jsonl
build\bin\AIEngine.exe watch --bot greedy --shots shots\check --shot-every 90 --report reports\w.json
```
- 画面を見るときは `watch --shots` で出た PNG（`shots\check\final.png` など）を画像として読む。
- `watch` は実際にウィンドウを開くので、ユーザーが PC を使っているときは `sim` を優先し、`watch` は短時間（`--frames` 指定）にする。
- シェーダ（`shaders/basic.hlsl`）は exe 隣のコピーが読まれる。ソースだけ直して再ビルドしない場合でも `build\bin\shaders\basic.hlsl` へコピーするか、再ビルドする。
- 終了コード: `sim`/`watch` は合格 0、不合格 1、引数エラー 2。

## 既知の技術メモ（D3D12 / Win32）
- スワップチェーンは FLIP_DISCARD、形式 `B8G8R8A8_UNORM`、2 バッファ。表示は「オフスクリーン RT に描く → バックバッファへ CopyTextureRegion → Present」。
- 読み戻し用バッファの RowPitch は 256 バイト境界（`rowPitch_ = (width*4 + 255) & ~255`）。PNG 書き出しは WIC（`png.cpp`）。`CoInitializeEx` は `main` で 1 回。
- ルートシグネチャはルート定数 4 ブロック（`b0` 32 + `b1` 16 + `b2` 4 + `b3` 4 = 56 DWORD、上限 64）。増やすときは上限に注意。`b0` = viewProj/camPos/sunDir+fog/ambient/fogColor、`b1` = model、`b2` = color(rgb)+grid(a)、`b3` = emissive(rgb)。
- HLSL は `#pragma pack_matrix(row_major)` + `mul(float4(p,1), M)` の行ベクトル規約。C++ 側は DirectXMath の S*R*T をそのまま渡す。ライトは **光源の方向**（`sunDir`）で、床法線 (0,1,0) と内積を取る。光源の向きを反転させない。
- HLSL の予約語に注意（`line` などは変数名にできない）。
- MSVC の `/I src` があるため、`src/` に `math.h` や `windows.h` など標準ヘッダと同名のファイルを置かない（標準ヘッダを隠してしまう）。
- 外部ライブラリは Phase 0 では入れていない。ビルドは `tools\build.bat`（VS 18 の vcvars64 + CMake + Ninja, Release 固定）。

## 実装の流れ（推奨）
1. 変更内容をコンポーネント/データ/CLI のどこに置くか決める（ゲーム固有のルールは `game.cpp` と `scenes/*.json` に閉じ込める）。
2. 実装 → `tools\build.bat` → `sim` で合格と `stateHash` 確認 → `watch --shots` で画像確認。
3. テストを追加/更新（新しいボット、`playtest.bat`、レポートのチェック項目など）。
4. README / `llms.txt` / AGENTS.md のうち関係するものを更新。
5. コミットメッセージは「何を」「なぜ」を 1 行で。

## 現在の未実装・次の候補（Phase 1）
- 物理: Jolt Physics（箱・カプセル・メッシュコライダー、キャラクターコントローラ）
- アセット: glTF/GLB 読み込み（cgltf 等の単一ヘッダ or 自前）、PNG テクスチャ読み込み（WIC で可能）、マテリアル
- 描画: シャドウマップ、トーンマップ、ポストプロセス、テクスチャ付き PBR、スキニング、FPS 表示や HUD テキスト描画
- ツール: MCP サーバー（stdio JSON-RPC で AI から `sim`/`watch`/状態取得を呼ぶ）、ホットリロード、シーン検証コマンド
- ゲーム基盤: イベント/Script、セーブ、設定、オーディオ、UI、パッケージング、CI
