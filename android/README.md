# FMSPC Android Player

FMSPC（SPC → YM2151 MDX/PDX 変換エンジン）と `mdxmini` を Android NDK（C/C++17）で直接動かす個人用ジュークボックスアプリです。

## 構成（本家との連動）

`android/app/src/main/cpp/CMakeLists.txt` がリポジトリルートの以下を直接参照します。

- `../src/`（SPC → MDX/PDX 変換コア）
- `../third_party/gme/`（Game_Music_Emu SPC コア）
- `../third_party/ymfm/`（音色探索時の YM2151 試験発音）
- `../player/mdx_mem.c`（インメモリ MDX 再生ラッパー）
- `../third_party/mdxmini/src/`（MDX デコーダ）

本家の `src/` に加えた音色推定や変換ロジックの修正は、そのまま Android 版の再ビルドに反映されます。

## 主な機能

- **SPC の連続再生**（v1.8.3 以降）では32ビットの内部オフセットを使い、長い曲も分割せずに変換・キャッシュします。旧版のキャッシュは更新後の初回再生時に再生成します。

- **ローカル再生（完全オフライン）**: Android の SAF フォルダ選択 / 単一ファイル選択で `.spc`・`.mdx`（同フォルダの `.pdx` 自動読み込み対応）を再生
- **端末内変換＆キャッシュ**: `.spc` を端末内で MDX/PDX に変換して再生し、変換結果をアプリ内キャッシュ（最大 64 MB）に保存して2回目以降を高速化
- **PCM モード切替**: `PCM:AUTO` / `PCM:DRUM` / `FM-ONLY`
- **ループモード**: `LOOP:OFF` / `LOOP:DIR` / `LOOP:1`
- **リアルタイムビジュアライザ**: 32バンド FFT スペアナ、ステレオオシロスコープ、16ch（FM 8ch + PCM 8ch）レベルメータ
- **バックグラウンド再生**: Foreground Service + 通知コントロール（前曲 / 再生・一時停止 / 次曲 / 停止）

## ビルド手順

1. リポジトリルートの `third_party/mdxmini/src/` に `mdxmini` のソースがあることを確認します。
2. Android SDK（API 35）、NDK、CMake 3.22.1、JDK 17 が利用可能な環境でビルドします。

```powershell
cd android
gradle assembleDebug
```

生成される APK: `android/app/build/outputs/apk/debug/app-debug.apk`

## ライセンス

Android プレイヤー APK は、`mdxmini`（GPL-2.0-or-later）、FMSPC / Game_Music_Emu（LGPL-2.1-or-later）、ymfm（BSD 3-Clause）、および AndroidX / Jetpack Compose / Kotlin ライブラリ（Apache-2.0）を結合しているため、[GNU General Public License v3.0 or later (GPL-3.0-or-later)](../COPYING.GPLv3) のもとで配布されます。詳細は [THIRD_PARTY_LICENSES.md](../THIRD_PARTY_LICENSES.md) を参照してください。
