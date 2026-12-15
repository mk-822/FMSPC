# Game_Music_Emu SPC core

This directory contains the SPC subset of [Game_Music_Emu 0.6.5](https://github.com/libgme/game-music-emu/releases/tag/0.6.5), originally written by Shay Green, licensed under [LGPL 2.1 or later](license.txt). The build links the sources directly. Rebuild with the included build.ps1 to modify or replace the core.

Source archive from https://codeload.github.com/libgme/game-music-emu/zip/refs/tags/0.6.5
SHA-256 95444046148720DFA74AD47641DCB0232EC3E3BBD8AB5C6A013C0857DA8B74BF

Local changes for FMSPC (2026-12-15)

- Snes_Spc.h provides read-only access to the DSP.
- Spc_Dsp.h and Spc_Dsp.cpp expose per-voice key-on counts, accumulated pre-volume signal energy and a 64-sample buffer of isolated output for PDX generation. Sample-directory reads wrap at the end of SPC RAM.
- The remaining files are the headers and translation units required to run this core.
