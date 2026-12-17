# AGENTS.md — このリポジトリで作業する AI へ

- エンジン本体は `AIEngine/` にある。作業前に `AIEngine/AGENTS.md`（規約・不変条件）と `AIEngine/llms.txt`（API / CLI リファレンス）、リポジトリ直下の `CODING_RULE.md`（コーディング規約）を読むこと。
- ビルド・テストは `AIEngine/` に移動してから `tools\build.bat` → `tools\playtest.bat`。変更後は必ず両方を通す。
- `main` には直接 push できない。`feature/<内容>` ブランチで作業し、Pull Request を出してチームメンバー 1 人の承認を得てからマージする。
- ビルド成果物（`build/`）・レポート（`reports/`）・スクリーンショット（`shots/`）はコミットしない。
