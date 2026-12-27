# SURFGM_R1 ("表" / Surface) 開発進捗ログ

全 6 フェーズの設計・実装・自動検証・配布パッケージングを完了しました。

## Phase 1: TinySoundFont 拡張コア & `MuseScore_General.sf2` 管理基盤 — [COMPLETED]
* `test_engine` 10/10 PASS（SF2.01 16/24bit パース、`MuseScore_General.sf2` 自動探索、GM/GS/XG バンク解決、4+1 バス分離、TVF/TVA、Hi-Hat チョーク、RT 0 allocs、並列ホットスワップ、WAV 出力）

## Phase 2: GM / GS / XG プロトコルルーター & LCD ドットマトリクスエンジン — [COMPLETED]
* `test_protocol` 10/10 PASS（GM 起動 → GS Reset / XG System On、GS 64B 10 ページ＆XG 48B 16×16 ドット、32 文字テキスト、分割 SysEx、マルチドラム化、RPN/NRPN、RT 0 allocs）

## Phase 3: システムエフェクト & マスターバス DSP — [COMPLETED]
* `test_dsp` 9/9 PASS（Reverb / Chorus / 11 種 Variation・Insertion EFX / Master Bus Limiter、16ch 64 ボイス負荷 <10% RT、RT 0 allocs）

## Phase 4: ゼロ依存 C++20 VST3 プラグイン統合 & ヘッドレスホスト検証 — [COMPLETED]
* `test_vst3_host` 10/10 PASS（`dlopen` 実ロード、Factory3、IMidiMapping、サンプル精度優先度スケジューラ、GS/XG 16×16 LCD SysEx、`"SFGM"` v1 状態復元、WAV 出力、リークゼロ）

## Phase 5: 「表 / SURFGM_R1」フロントパネル GUI & X11/Win32 `IPlugView` — [COMPLETED]
* `test_gui` 5/5 PASS（1040×620 ハードウェアパネル、GM/GS/XG 3 場面 PNG 検証、マウス操作ヒットテスト、`xvfb-run` 下 X11 `IPlugView` 実アタッチ・描画・デタッチ）

## Phase 6: SMF 統合レンダラ・回帰テスト・クロスビルド構成・配布パッケージ — [COMPLETED]
* `test_smf_regression` 4/4 PASS（GM/GS/XG Format-1 SMF 回帰レンダリング＋`surfgm_render` CLI E2E 検証、MinGW-w64 Windows クロスビルド構成、クリーン展開再ビルド検証済み `surfgm_r1_vsti_complete.zip`）
