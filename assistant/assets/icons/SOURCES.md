# icons pack — sources

| Item | Value |
|---|---|
| Pack | `icons` |
| Contents | 16 procedural glyphs: home, search, settings, wifi, battery, sun, cloud, warning, check, close, play, pause, mic, clock, folder, star |
| Origin | Drawn by Klina code (`IconRenderer.cpp`) from lines, arcs and dots |
| Third-party files | None |
| License | CC0-1.0 (see `LICENSE.txt`) |
| Retrieved | 2026-11-25 |
| Modifications | None; the glyphs exist only as code |

## Why procedural

Material Symbols (Apache-2.0) is preferred for real icon packs. The current
needs are the `pack:name` contract, manifest validation and the missing-asset
fallback. Shipping a two-megabyte PNG subset would add a texture format
and atlas pipeline that the renderer does not have yet. The procedural set keeps
the runtime offline and the repository small; replacing it later only requires
file-backed entries in `manifest.json`, because `icons:name` stays the same.

Unknown names (including future file-backed names that do not exist yet) draw a
visible placeholder glyph instead of nothing.
