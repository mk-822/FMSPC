# mdxmini (MDX/PDX playback library)

This directory contains the C playback core of [mdxmini](https://github.com/mistydemeo/mdxmini/tree/003531a471c1955f4ed4357d0e2a6cba809c34a0), originally derived from `mdxplay` by Daisuke Nagano and converted to a library by BouKiCHi, maintained by Misty De Meo. See [AUTHORS](AUTHORS) for full credits.

- License: [GNU General Public License v2.0 or later (GPL-2.0-or-later)](COPYING)
- Upstream commit: `003531a471c1955f4ed4357d0e2a6cba809c34a0`
- Local modifications: None (verbatim subset of `src/` required to build the player and test renderer).

## Usage in FMSPC

- **Console converter (`FMSPC.exe`)** does **not** link against `mdxmini` and remains licensed under LGPL-2.1-or-later.
- **Windows player (`FMSPCPlayer.exe`)** links against `mdxmini`; the combined binary is distributed under GPL-2.0-or-later.
- **Android player (`FMSPCPlayer.apk`)** links against `mdxmini` and Apache-2.0 AndroidX/Jetpack/Kotlin libraries; the combined binary is distributed under GPL-3.0-or-later (see `COPYING.GPLv3`).
