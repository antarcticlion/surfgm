# 表（おもて / Surface）— `SURFGM_R1`

**GM / GS / XG 統合対応・SoundFont 2 (`MuseScore_General.sf2` 標準) ベース PCM プレイバッカー VSTi & SMF レンダラ**

ゼロ依存 C++20 で構築された、90 年代ハードウェア PCM 音源モジュール（SC-88 / MU100 系）の操作感と **GS / XG 音源液晶画面（16×16 ドットマトリクス＆2×16 テキスト LCD）** を再現した VST3 インストゥルメントです。

---

## 主な特徴

* **GM 起動 → GS / XG リセットで自動規格切替**
  * 起動時は **GM** 音源として動作し、MIDI ストリーム上の **GS Reset** (`F0 41 .. 42 12 40 00 7F 00 41 F7`) または **XG System On** (`F0 43 1n 4C 00 00 7E 00 F7`) を受信すると、各規格のバンク解決・マルチドラム化・NRPN・SysEx・エフェクト・LCD バックライト色へ即座に遷移します（パネルから `AUTO / GM / GS / XG` ロックおよび手動リセット可能）。
* **標準サウンドフォント `MuseScore_General.sf2` 自動探索**
  * FluidSynth / EMU8000 互換 attenuation 係数（`0.4`）を既定採用し、`MuseScore_General.sf2` の音色バランスを忠実に再生。
  * 要求 `(Bank, Program)` が不在時は `完全一致 → カスタム上書き → 規格エイリアス → Capital Tone (Bank 0) → ドラム 128:0` へ自動フォールバック。
  * ロックフリー RCU / エポック回収により、オーディオ再生中の安全な SF2 ホットスワップに対応。
* **GS / XG 音源液晶画面（16×16 ドットマトリクス＆32 文字テキスト）完全対応**
  * **Roland GS Display** (`Model 0x45`): Display Letter (`10 00 ofs`)、Display Bitmap 16×16 / 64 バイト・10 ページ (`10 01..0A ofs`)、Page Select (`10 20 00`)。
  * **Yamaha XG Display** (`Model 0x4C`): Display Letter (`06 00 ofs`)、Display Bitmap 16×16 / 48 バイト 7+7+2 縦バンド (`07 00 ofs`)。
  * 動作規格に応じて LCD バックライト色が **GM（アンバー）／GS（オレンジ）／XG（グリーン）** へ連動切替。
* **4+1 バス分離 PCM エンジン & システム／インサーション DSP**
  * リアルタイム TVF（Cutoff / Resonance）・TVA（Attack / Decay / Release）・Vibrato・12 音 Scale Tuning・ドラムキー別パラメータ・`exclusiveClass`（ハイハットチョーク）対応。
  * **Reverb**（Room/Hall/Plate/Stage/Delay/PanDelay）、**Chorus**（Chorus1〜4/Flanger/Celeste）、**Variation / Insertion Multi-EFX**（11 アルゴリズム）、**Master Bus**（10Hz DC Blocker + 2-Band EQ + Soft-Knee Limiter）。
* **外部 SDK 非依存の VST3 プラグイン & ネイティブ GUI**
  * Linux VST3（`SURFGM_R1.so` + X11 `IPlugView`）および Windows x64 VST3（`SURFGM_R1.vst3` + Win32 `IPlugView`）を単一コードベースでビルド可能。
  * スタンドアロン SMF-to-WAV + パネル PNG 書き出しツール `surfgm_render` を同梱。

---

## フロントパネル（実機信号駆動スクリーンショット）

| GM モード（アンバー LCD） | GS モード（オレンジ LCD + 16×16 ドット） | XG モード（グリーン LCD + 16×16 ドット） |
| :---: | :---: | :---: |
| ![GM Panel](docs/images/panel_gm.png) | ![GS Panel](docs/images/panel_gs.png) | ![XG Panel](docs/images/panel_xg.png) |

---

## サウンドフォント（`MuseScore_General.sf2`）の配置

以下の優先順で `MuseScore_General.sf2` を自動探索します。

1. 状態保存された SF2 パス / `--sf2` 指定パス
2. 環境変数 `SURFGM_SOUNDFONT`
3. プラグイン同階層 `soundfonts/MuseScore_General.sf2` または同階層直下
4. OS 標準パス
   * **Linux**: `~/.local/share/soundfonts/`, `~/.config/SURFGM_R1/`, `/usr/share/sounds/sf2/`, `/usr/share/soundfonts/`, `/usr/share/mscore-*/sound/`
   * **Windows**: `%APPDATA%\SURFGM_R1\`, `%ProgramFiles%\MuseScore 4\sound\`, `%ProgramFiles%\MuseScore 3\sound\`

---

## ビルド方法

### Linux（VST3 + CLI + 全 6 フェーズ自動テスト）

```bash
cd surfgm_r1
./build.sh
# または: make
```

生成物:
* VST3 バンドル: `build/SURFGM_R1.vst3/Contents/x86_64-linux/SURFGM_R1.so`
* CLI レンダラ: `build/surfgm_render`

### CMake ビルド（Linux / Windows 共通）

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

### Windows x64 クロスビルド（WSL2 / Linux から MinGW-w64）

```bash
sudo apt-get install g++-mingw-w64-x86-64
./build_win.sh
# または CMake ツールチェーン使用:
# cmake -B build-win64 -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-mingw64.cmake -DCMAKE_BUILD_TYPE=Release
# cmake --build build-win64 -j
```

生成物:
* Windows VST3: `build-win64/SURFGM_R1.vst3/Contents/x86_64-win/SURFGM_R1.vst3`
* Windows CLI: `build-win64/surfgm_render.exe`

---

## CLI レンダラ (`surfgm_render`) 使い方

```bash
./build/surfgm_render song.mid output.wav \
  --sf2 /usr/share/sounds/sf2/MuseScore_General.sf2 \
  --rate 44100 \
  --mode auto \
  --tail 2.0 \
  --lcd-png final_panel.png
```

## 配布について（ソースのみ・各自ビルド）

本プロジェクトは**ビルド済みバイナリ（リリース／インストーラ）を配布しません**。
ソースコードを公開し、利用者各自の環境でビルドしてもらう形を取ります。

理由: 配布バイナリにはコード署名（Authenticode）が付いていないため、
Windows の SmartScreen やウイルス対策ソフト（ESET 等）が署名なしの
汎用インストーラを誤検知して警告・隔離することがあります
（検出名が出てもマルウェアではありませんが、利用者の手間と混乱を招くため、
誤検知されやすい配布形態を避けます）。**コードサイニング証明書を取得したら、
署名済みバイナリのリリースを公開する予定です。**

現在は GitHub Actions による CI ビルド（成果物はワークフローの成果物として
公開される未署名バイナリ）を導入し、コードサイニング証明書
（SignPath Foundation）の申請に向けたビルドの透明性を確保しています。
証明書を取得するまでは、CI で生成された成果物にもコード署名は付かないため、
Windows の SmartScreen やウイルス対策ソフトが警告・隔離することがあります。

### ビルドとインストール

上記「ビルド方法」の手順でビルドし、生成物 `SURFGM_R1.vst3`
（Windows: `build-win64/SURFGM_R1.vst3`、Linux:
`build/SURFGM_R1.vst3`）を VST3 検索パスへコピーしてください。

* **Windows**: `%LOCALAPPDATA%\Programs\VST3\`、または
  `C:\Program Files\Common Files\VST3\`
* **Linux**: `~/.vst3/`

サウンドフォントはビルドには同梱されません。上記
「サウンドフォントの配置」節の探索先に `MuseScore_General.sf2`
（MuseScore 公式配布や Debian パッケージ等、MIT License）を
置いてください。別のフォントを使う場合は環境変数
`SURFGM_SOUNDFONT` でパスを指定できます。

## ライセンス
GNU General Public License v2.0 以降（GPL-2.0-or-later）。
詳細は `LICENSE` を参照してください。
