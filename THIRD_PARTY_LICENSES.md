# Third-Party Licenses and Distribution Terms

## Distribution Licenses by Build Target

| Artifact | Effective License | Linked Components |
| --- | --- | --- |
| Console converter (`FMSPC.exe`) | **LGPL-2.1-or-later** (+ BSD-3-Clause notice) | FMSPC core (LGPL-2.1-or-later), Game_Music_Emu SPC core (LGPL-2.1-or-later), ymfm OPM (BSD-3-Clause) |
| Windows player (`FMSPCPlayer.exe`) | **GPL-2.0-or-later** (+ BSD-3-Clause notice) | Converter components + ymfm OPNA (BSD-3-Clause) + mdxmini (GPL-2.0-or-later) |
| Android player (`FMSPCPlayer.apk`) | **GPL-3.0-or-later** (+ BSD-3-Clause & Apache-2.0 notices) | Converter components + mdxmini (GPL-2.0-or-later) + AndroidX / Jetpack Compose / Kotlin standard & coroutines libraries (Apache-2.0) |

Full license texts included in this repository:

- GNU Lesser General Public License v2.1: [LICENSE](LICENSE)
- GNU General Public License v2.0: [third_party/mdxmini/COPYING](third_party/mdxmini/COPYING)
- GNU General Public License v3.0: [COPYING.GPLv3](COPYING.GPLv3)
- BSD 3-Clause (ymfm): [third_party/ymfm/LICENSE](third_party/ymfm/LICENSE)

Corresponding source code for all binaries is available at:
https://github.com/mk-822/FMSPC

---

## Bundled Third-Party Components

### 1. Game_Music_Emu 0.6.5 (SPC subset)
- Location: `third_party/gme/`
- Author: Shay Green (blargg) and contributors
- Upstream: https://github.com/libgme/game-music-emu/releases/tag/0.6.5
- License: GNU Lesser General Public License v2.1 or later (`third_party/gme/license.txt`)
- Local changes: Documented in `third_party/gme/README.md`

### 2. ymfm (OPM and OPNA subset)
- Location: `third_party/ymfm/`
- Copyright (c) 2021, Aaron Giles
- Upstream: https://github.com/aaronsgiles/ymfm/tree/7c14828549bcfc0fde5347aa32518eb25386d68b
- License: BSD 3-Clause License (`third_party/ymfm/LICENSE`)

### 3. mdxmini (MDX/PDX playback library)
- Location: `third_party/mdxmini/`
- Authors: milk.K, K.MAEKAWA, Missy.M, Daisuke Nagano, BouKiCHi, Misty De Meo, Jarek Burczynski (`third_party/mdxmini/AUTHORS`)
- Upstream: https://github.com/mistydemeo/mdxmini/tree/003531a471c1955f4ed4357d0e2a6cba809c34a0
- License: GNU General Public License v2.0 or later (`third_party/mdxmini/COPYING`)

### 4. Android Dependencies (Android APK only)
- AndroidX (`core-ktx`, `lifecycle-runtime-ktx`, `activity-compose`, `documentfile`, `media`) — Apache License 2.0 (Copyright The Android Open Source Project)
- Jetpack Compose (`compose-bom`, `ui`, `material3`, `material-icons-extended`) — Apache License 2.0 (Copyright The Android Open Source Project)
- Kotlin standard library & `kotlinx-coroutines-android` — Apache License 2.0 (Copyright JetBrains s.r.o. and Kotlin Programming Language contributors)

### YM2608-compatible rhythm samples (Windows player)

[YM2608 風リズム音源音色データ Ver.2.0](https://packensoft.music.coocan.jp/rpi/pc88/support.htm#rhythm)
by メモル (Memoru). The author permits distribution and incorporation into free or paid software.
See [the original notice, converted from Shift JIS to UTF-8](third_party/2608modoki2/2608modoki2.txt).
The Windows player includes a resampled, trimmed ADPCM-A conversion of the six compatible WAVs.
To reproduce the bank, extract [2608modoki2.lzh](https://packensoft.music.coocan.jp/rpi/pc98/2608modoki2.lzh)
and run `python third_party/2608modoki2/encode.py <directory-containing-WAVs>`.

### RSN input

The Android player links the RAR subset of [unarr v1.2.1](https://github.com/selmf/unarr/tree/v1.2.1)
([LGPL v3](third_party/unarr/COPYING), [credits and public domain components](third_party/unarr/AUTHORS))
and uses [libarchive-android 1.1.6](https://github.com/zhanghai/libarchive-android/tree/v1.1.6)
for RAR5. See the [APK notices](android/app/src/main/assets/LICENSES.txt).
Windows uses the system archive reader where available and can invoke an installed 64-bit
7-Zip in Program Files for archives the system reader cannot decode. Neither is bundled.
