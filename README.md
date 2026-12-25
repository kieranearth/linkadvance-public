# LinkAdvance: policies and open-source code

This repository holds the public parts of **LinkAdvance**, a GBA-compatible emulator for Android with online and Wi-Fi link-cable play. The app itself is not open source; this repository contains only:

| Path | What it is |
| --- | --- |
| `index.html`, `privacy-policy.html`, `delete-account.html`, `assets/` | The app's website, privacy policy and account deletion page, served with GitHub Pages. |
| `mgba-0.11.0/` | The source code of the mGBA emulator core used in current LinkAdvance builds, with LinkAdvance's changes applied, under the Mozilla Public License 2.0. |
| `mgba-0.10.5/` | The unmodified mGBA source used by earlier LinkAdvance builds, under the Mozilla Public License 2.0. |

## mGBA source code (MPL-2.0)

### Current builds: `mgba-0.11.0/` (modified)

LinkAdvance includes [mGBA](https://mgba.io/) **0.11.0** by Jeffrey Pfau and contributors, licensed under the [Mozilla Public License 2.0](mgba-0.11.0/LICENSE), **with modifications**.

- `mgba-0.11.0/` is the upstream release tag [`0.11.0`](https://github.com/mgba-emu/mgba/tree/0.11.0) (commit `d93e4449b8b2ed334e70bd1eb629d3a4484851cb`) with the ten patches in [`mgba-0.11.0/linkadvance-patches/`](mgba-0.11.0/linkadvance-patches) applied in name order. Only the `cinema/` folder of upstream test fixtures, which is not part of any build, is left out.
- Patches 01–09 change link-cable (serial I/O) timing and make savestates restore exactly. They come from [tangobattle/mgba](https://github.com/tangobattle/mgba) and the `gba-mgba-dual` series in [Squirbie/handheld-link-cores](https://github.com/Squirbie/handheld-link-cores), both MPL-2.0, rebased onto 0.11.0. Each patch file names its origin.
- Patch 10 adds the Wireless Adapter peripheral (`src/gba/sio/rfu.c`) from [GamesExObscura/mGBAX](https://github.com/GamesExObscura/mGBAX), MPL-2.0, unchanged.
- [`mgba-0.11.0/linkadvance-radio/`](mgba-0.11.0/linkadvance-radio) holds `pokemon_radio.h` and `pokemon_radio.cpp`, the online radio that connects two phones' Wireless Adapters. They are a port of mGBAX's `PokemonRadio` (MPL-2.0) and are published under the same licence. They are not part of the mGBA build itself.
- To reproduce the tree: check out tag `0.11.0`, then run `git apply` on each file in `linkadvance-patches/` in name order.
- Build settings: a static library (`LIBMGBA_ONLY=ON`, `BUILD_STATIC=ON`) with these optional features off: `USE_ZLIB`, `USE_PNG`, `USE_LIBZIP`, `USE_MINIZIP`, `USE_LZMA`, `USE_SQLITE3`, `USE_ELF`, `USE_EDITLINE`, `USE_DISCORD_RPC`, `USE_FFMPEG`, `USE_LIBAV`, `ENABLE_SCRIPTING`, `USE_JSON_C`, `BUILD_TEST`, `BUILD_EXAMPLE`. On Android it is compiled with `-O3`.
- If a future release changes mGBA files again, the changed source is published here with that release.

### Earlier builds: `mgba-0.10.5/` (unmodified)

`mgba-0.10.5/` is the upstream release tag [`0.10.5`](https://github.com/mgba-emu/mgba/tree/0.10.5) (commit `26b7884bc25a5933960f3cdcd98bac1ae14d42e2`), unmodified, with the same build settings and without `cinema/`.

### Both

- The app uses mGBA's built-in clean-room HLE BIOS. No Nintendo BIOS, ROMs or other copyrighted game files are included in the app or in this repository.
- The files in both folders keep their own copyright and licence notices. Third-party code bundled inside mGBA (under `src/third-party/`) is under its own licences.

## Policies

- Privacy policy: `privacy-policy.html`
- Account deletion: `delete-account.html`

## Licence

**Only the `mgba-0.11.0/` and `mgba-0.10.5/` folders are open source**, under the Mozilla Public License 2.0 (see the `LICENSE` file in each).

The Roboto Flex font in `assets/roboto-flex-latin.woff2` is by The Roboto Flex Project Authors, under the SIL Open Font License 1.1 (see `assets/roboto-flex-OFL.txt`).

Everything else in this repository (`README.md`, `index.html`, `privacy-policy.html`, `delete-account.html` and the rest of `assets/`) is © 2026 LinkAdvance. **All rights reserved.** No licence is granted to copy, modify or redistribute these files. The LinkAdvance app and its source code are proprietary and are not published here.
