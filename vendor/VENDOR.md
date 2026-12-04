# Vendored third-party code

Every dependency is a single-header / single-TU library, vendored so the project builds
with only `g++` (this machine has no cmake, make, ninja, or meson). No network access is
needed after checkout.

Pinned by content hash, not by tag: the upstream repos are low-release-cadence or
release-free, so the SHA-256 is the identity.

| File | Upstream | SHA-256 (first 16) | License | Used for |
|---|---|---|---|---|
| `nuklear.h` | github.com/vurtun/nuklear (master) | `6f38013aca93fc3f` | Public domain (stated in-file, line ~30) | Immediate-mode UI |
| `cgltf.h` | github.com/jkuhlmann/cgltf (master) | `efb169dee911696b` | MIT (`LICENSE.cgltf`) | glTF/GLB import |
| `stb_image.h` | github.com/nothings/stb (master) | `dfc2aadda6295f67` | MIT / public domain (`LICENSE.stb`) | JPEG/PNG decode |
| `rgbcx.h` | github.com/richgel999/bc7enc (master) | `0f71984084336191` | MIT **or** Boost 1.0, dual (`LICENSE.rgbcx`) | BC1/BC3/BC4/BC5 encode |
| `rgbcx_table4.h` | same repo | `5051cf4ce17cb1f9` | same | required lookup table for rgbcx |
| `miniz_export.h` | **hand-written stub** | — | ours | replaces miniz's CMake-generated export header |
| `miniz.h` | github.com/richgel999/miniz (master) | `2b9c48355793988f` | Public domain (unlicense statement in-file) | zip packaging — **not yet compiled in** |

## Notes that will save you time

- **`rgbcx.h` does not include the C runtime headers it uses.** Including it cold fails on
  `memset`/`fabs`. Our implementation TU `src/tex/ts_rgbcx.cpp` includes
  `stdlib.h/string.h/math.h` first — do not include `rgbcx.h` with
  `RGBCX_IMPLEMENTATION` anywhere else.
- **`rgbcx.h` is encode-only.** The BC1–BC5 decoders live in `bc7decomp.*` in the same
  repo, which we deliberately did not take: ThunderSkin ships its own independent
  decoders (`src/tex/ts_encode.cpp`) so that round-trip tests actually prove something.
- **`rgbcx::init()` must be called once** before any BC1 encoding, and it mutates global
  state — not safe to call while other threads are encoding.
- **`miniz@master`'s `miniz.h` is not the amalgamated single header**: it includes
  `miniz_common.h`, `miniz_tdef.h`, `miniz_tinfl.h`, `miniz_zip.h`. Until we either grab
  the amalgamated release or vendor those 8 files, miniz stays out of the build. Zip
  output is an M4 concern.
- **Nuklear ships no D3D11 backend** (`renderer/nuklear_d3d11.h` is 404 on both `master`
  and `main`, and `ImmediateMode/nuklear` no longer serves files). We write our own
  submit backend in `src/gfx/ts_nk_d3d11.*`.

## License hygiene for any future distribution

- Bundling is permitted for all of the above; keep this directory's `LICENSE.*` files.
- `rgbcx.h` dual-licensed: we declare MIT.
- Nothing here is GPL/AGPL. Note that community tools in this space *are* copyleft
  (`Slyvred/wt-skin-manager` GPL-3.0, `HaiMFeng/WarThunderSkinManager` AGPL-3.0,
  `FakeSeven7/WarThunderModuleTool` GPL-3.0, `AvroraCL/AIAS` LGPL-3.0) — do not paste
  code from those into this tree.
- Game assets are never bundled (Gaijin ToS; also `wt-unpack` explicitly says not to
  redistribute them).
