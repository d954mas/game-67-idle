# Item icons of the test consumer

Six icons for the consumer's Items catalog, 128×128 RGBA on a transparent background.
`src/build_packs.c` packs them into the `icons` atlas as `icons/<name>` (RECT,
`allow_transform=false`).

- **Origin:** sourced. Author: Kenney (https://kenney.nl).
- **License:** CC0 1.0 (https://creativecommons.org/publicdomain/zero/1.0/), named in each
  pack's `License.txt`. No attribution required.
- **Changes:** the white glyph was recolored and its alpha kept; the 100×100 sources were
  upscaled to 128 (Lanczos).

| File | Pack | Glyph | Source size | Color | sha256 of the committed file |
| --- | --- | --- | --- | --- | --- |
| `gold.png` | [Game Icons (Expansion)](https://kenney.nl/assets/game-icons-expansion) | `coin` | 100×100 | `#FFB300` | `bc6d1e2b3f2ce81495198defc02a9a48d5ba78697b9f4a432ff43241beb5908a` |
| `xp.png` | [Game Icons](https://kenney.nl/assets/game-icons) | `star` | 100×100 | `#29B6F6` | `c907663e17116beedf86cd5a4df814bd6da1ffefbf90e507740b48a7dc43cea4` |
| `energy.png` | [Game Icons](https://kenney.nl/assets/game-icons) | `power` | 100×100 | `#FFEB3B` | `1bf743020a400c09a564e2b6047a4e55e7199743b015ce4e25675a20896636db` |
| `potion.png` | [Board Game Icons](https://kenney.nl/assets/board-game-icons) | `flask_full` | 128×128 | `#E53935` | `3d5d664a7b141bb1efa9d9bb12d71bc6d42141e1ef1f5dc760a39c78837a184d` |
| `sword.png` | [Board Game Icons](https://kenney.nl/assets/board-game-icons) | `sword` | 128×128 | `#B0BEC5` | `648d6a21a19583a8bf405b000515ba63ccd5751d47594fac9878253dcb6e2cdd` |
| `wood.png` | [Board Game Icons](https://kenney.nl/assets/board-game-icons) | `resource_wood` | 128×128 | `#8D6E63` | `52eec1a49d5376f49c76358c2457734a3c44c5bb0ccdd52bdca7c1254e9e4df5` |

No checked Kenney pack had a lightning glyph, so the power button stands for energy.
