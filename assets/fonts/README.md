<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the NXAevora contributors -->

# Fonts of the in-game user interface

These fonts are for the in-game user interface. They are not data of the game. Roboto and Noto Sans JP are under
the SIL Open Font License 1.1, and their license text is in this folder. Material Symbols Rounded is under the Apache
License 2.0, and its license text is in this folder. The text fonts are not changed.

| File | Font | Source | SHA-256 |
| --- | --- | --- | --- |
| `Roboto-Variable.ttf` | Roboto, variable (`wdth`, `wght`) | `ofl/roboto/Roboto[wdth,wght].ttf` in `google/fonts` at commit `6c1dbe27dcf7d817d4b62cec033ba77fa8e2a5ec` | `d7598e12c5dbef095ff8272cfc55da0250bd07fbdecbac8a530b9b277872a134` |
| `NotoSansJP-Regular.otf` | Noto Sans JP, Regular, the subset OTF | `Sans/SubsetOTF/JP/NotoSansJP-Regular.otf` in `notofonts/noto-cjk` at commit `f8d157532fbfaeda587e826d4cd5b21a49186f7c` | `dff723ba59d57d136764a04b9b2d03205544f7cd785a711442d6d2d085ac5073` |
| `Roboto-OFL.txt` | License of Roboto | same commit as the font | `061402327a96aadb0bfb694a960ed289ecd38d383e396243831ab81feb109c41` |
| `NotoSansJP-OFL.txt` | License of Noto Sans JP | `Sans/LICENSE`, same commit as the font | `6a73f9541c2de74158c0e7cf6b0a58ef774f5a780bf191f2d7ec9cc53efe2bf2` |
| `MaterialSymbols-LICENSE.txt` | License of Material Symbols (Apache License 2.0) | `LICENSE`, same commit as the icon font | `58d1e17ffe5109a7ae296caafcadfdbe6a7d176f0bc4ab01e12a689b0499d8bd` |
| `MaterialSymbolsRounded-Subset.ttf` | Material Symbols Rounded, the static instance FILL 0, GRAD 0, opsz 24, wght 400, with the 21 icons of the engine menu | `variablefont/MaterialSymbolsRounded[FILL,GRAD,opsz,wght].ttf` in `google/material-design-icons` at commit `10ecc14790612ca8fd164e3f4ffe9c16fc50d5b7` | `d14d3584fc8b2acebb4cec405e70c46b22b6960641170ee5e1316d37c5e932ec` |

Roboto is a variable font. The text renderer of Dear ImGui (stb_truetype) draws its default instance, which is the
Regular weight. Noto Sans JP is the subset OTF of the Japanese set, with the glyphs of the Japanese character sets.
It is about 4.5 MB.

Material Symbols Rounded is the icon font of the engine menu (`docs/dev/engine/engine-menu.md`). The license text is
`MaterialSymbols-LICENSE.txt`. Make `MaterialSymbolsRounded-Subset.ttf` again
with `python tools/subset_icon_font.py assets/fonts/MaterialSymbolsRounded-Subset.ttf --cache <folder>`: the tool
downloads the pinned commit, fixes the axes to FILL 0, GRAD 0, opsz 24 and wght 400, and keeps only the code points
of the 21 icons of the menu.

The runtime reads each font from its file in `<data folder>/fonts/`, the folder beside the program that holds the
game's files, when that file is there. When a file is not there, the runtime uses the copy that is compiled into the
program: Roboto and the Material Symbols Rounded subset, which the build makes from this folder, and the Noto Sans JP
subset of the shared fonts for Japanese text. No font needs to be copied by hand. A user can still place a file in
`<data folder>/fonts/`, for example the full `NotoSansJP-Regular.otf`, when the text needs characters outside the
subset. The engine menu logs one line only when no Latin font or no icon font is available: `imgui: no Latin font, the
built-in font is used` or `imgui: no icon font, the text font is used`. The full rule is in [section 5 of the engine
menu design](../../docs/dev/engine/engine-menu.md#5-theme).

