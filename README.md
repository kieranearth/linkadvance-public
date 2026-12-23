# LinkAdvance: policies and open-source code

This repository holds the public parts of **LinkAdvance**, a GBA-compatible emulator for Android with online and Wi-Fi link-cable play. The app itself is not open source; this repository contains only:

| Path | What it is |
| --- | --- |
| `index.html`, `privacy-policy.html`, `delete-account.html`, `assets/` | The app's website, privacy policy and account deletion page, served with GitHub Pages. |
| `mgba-0.10.5/` | The source code of the mGBA emulator core used in LinkAdvance, published under the Mozilla Public License 2.0. |

## mGBA source code (MPL-2.0)

LinkAdvance includes [mGBA](https://mgba.io/) **0.10.5** by Jeffrey Pfau and contributors, licensed under the [Mozilla Public License 2.0](mgba-0.10.5/LICENSE).

- `mgba-0.10.5/` is the upstream release tag [`0.10.5`](https://github.com/mgba-emu/mgba/tree/0.10.5) (commit `26b7884bc25a5933960f3cdcd98bac1ae14d42e2`), **unmodified**. Only the `cinema/` folder of upstream test fixtures, which is not part of any build, is left out.
- LinkAdvance makes **no changes** to any mGBA file. If a future release modifies mGBA files, the modified files will be published here with that release.
- LinkAdvance builds mGBA as a static library (`LIBMGBA_ONLY=ON`, `BUILD_STATIC=ON`) with these optional features switched off: `USE_ZLIB`, `USE_PNG`, `USE_LIBZIP`, `USE_MINIZIP`, `USE_LZMA`, `USE_SQLITE3`, `USE_ELF`, `USE_EDITLINE`, `USE_DISCORD_RPC`, `USE_FFMPEG`, `USE_LIBAV`, `ENABLE_SCRIPTING`, `USE_JSON_C`, `BUILD_TEST`, `BUILD_EXAMPLE`. On Android it is compiled with `-O3`.
- The app uses mGBA's built-in clean-room HLE BIOS. No Nintendo BIOS, ROMs or other copyrighted game files are included in the app or in this repository.

The files in `mgba-0.10.5/` keep their own copyright and licence notices. Third-party code bundled inside mGBA (under `mgba-0.10.5/src/third-party/`) is under its own licences.

## Policies

- Privacy policy: `privacy-policy.html`
- Account deletion: `delete-account.html`

## Licence

**Only the `mgba-0.10.5/` folder is open source**, under the Mozilla Public License 2.0 (see `mgba-0.10.5/LICENSE`).

The Roboto Flex font in `assets/roboto-flex-latin.woff2` is by The Roboto Flex Project Authors, under the SIL Open Font License 1.1 (see `assets/roboto-flex-OFL.txt`).

Everything else in this repository (`README.md`, `index.html`, `privacy-policy.html`, `delete-account.html` and the rest of `assets/`) is © 2026 LinkAdvance. **All rights reserved.** No licence is granted to copy, modify or redistribute these files. The LinkAdvance app and its source code are proprietary and are not published here.
