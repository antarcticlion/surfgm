# 表（おもて / Surface）— `SURFGM_R1` 技術仕様書

## 1. 製品基本仕様
* **名称 / 読み**: 表（おもて / Surface）
* **型番**: `SURFGM_R1`
* **VST3 Class UID**: `0x53555246, 0x474D5231, 0xA8C419E2, 0x00000001`（Single-Component `Instrument|Synth`）
* **標準サウンドフォント**: `MuseScore_General.sf2`（FluidSynth / EMU8000 互換 attenuation scale `0.4`）
* **起動規格**: **GM**（Ch10 ドラム固定、Bank Select 無視で Bank 0 解決）
* **同時発音数**: 既定 64 ボイス（設定範囲 16〜256、事前確保固定プール、RT ゼロアロケーション）
* **補間方式**: 4 点 Cubic Hermite（Catmull-Rom）既定／Linear 切替可

## 2. 対応 SysEx 一覧
* **GM System On / GM2 System On / GM Off**: `F0 7E <dev> 09 01/03/02 F7`
* **Universal Master Volume / Master Fine Tune**: `F0 7F <dev> 04 01/03 <lsb> <msb> F7`
* **GS Reset / SC-88 Mode Set**: `F0 41 <dev> 42 12 40 00 7F 00 <sum> F7`, `F0 41 <dev> 42 12 00 00 7F <m> <sum> F7`
* **GS System / Reverb / Chorus / EFX / Patch Part / Drum Setup**: `40 00 xx`, `40 01 xx`, `40 03 xx`, `40 1p xx`, `40 4p 22`, `41 pp nn`
* **XG System On / All Param Reset**: `F0 43 1n 4C 00 00 7E/7F 00 F7`
* **XG System / Effects / Multi Part / Drum Setup**: `00 00 xx`, `02 01 xx`, `08 pp xx`, `3n nn xx`

## 3. GS / XG 音源液晶画面（LCD）ドットマトリクス & テキスト仕様
* **Roland GS Display (`Model 0x45`)**:
  * Display Letter (32 文字): `F0 41 <dev> 45 12 10 00 <ofs> <ascii...> <sum> F7`
  * Display Bitmap (16×16 / 64 バイト / Page 1〜10): `F0 41 <dev> 45 12 10 <01..0A> <ofs> <data...> <sum> F7`（4 縦ストリップ×16 行、`bit4..bit0`）
  * Page Select: `F0 41 <dev> 45 12 10 20 00 <00..0A> <sum> F7`
* **Yamaha XG Display (`Model 0x4C`)**:
  * Display Letter (32 文字): `F0 43 1n 4C 06 00 <ofs> <ascii...> F7`
  * Display Bitmap (16×16 / 48 バイト): `F0 43 1n 4C 07 00 <ofs> <data...> F7`（3 横バンド 7+7+2 ドット×16 列、`bit6` 上端）

## 4. VST3 パラメータ & 状態チャンク (`"SFGM"` v1)
* コア 10 パラメータ: `0 Master Gain`, `1 Standard Mode`, `2 Max Polyphony`, `3 FX Bypass`, `4 Master Limiter`, `5 Master EQ Low`, `6 Master EQ High`, `7 Interpolation`, `8 GS Checksum`, `9 Manual Reset`
* `IMidiMapping`: `0x00010000 + ch * 256 + ctrl`（16ch × CC 0..127 / AfterTouch 128 / PitchBend 129 / ProgramChange 130）
* バイナリ状態チャンク: Magic `0x4D474653` (`"SFGM"` LE) + Version `1` + パラメータ群 + UTF-8 SoundFont パス
