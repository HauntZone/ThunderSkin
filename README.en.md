# ThunderSkin

**Paint War Thunder vehicle liveries directly on the 3D model** — a native Windows tool
(Direct3D11 + Win32 + nuklear), a single static exe, exporting a `UserSkins` folder the game
reads as-is.

- Simplified Chinese UI (with IME input), one click to switch to English
- No install, no Python / .NET / runtime dependencies (~1.3 MB, statically linked)
- Untouched skins export **byte-for-byte identical** to the input (locked by a regression test)

[中文 README](README.md)

![ThunderSkin Chinese UI](docs/img/screenshot-ui-zh.png)

## Features

| Capability | Details |
|---|---|
| Paint on the model | Left-drag to paint. UV-space GPU rasterization + an ownership pass, so strokes on shared UVs are deterministic and order-independent |
| Three brush modes | **Colour** (RGB) / **Mask** (camo overlay alpha) / **Decal stamp** (tip = 8 built-in shapes or an imported image) |
| Camouflage | World-space noise blocks: scale, feather, seed, 2–4 colours |
| Layers | Up to 8 colour layers per paint target (add / delete / show / hide / opacity); decals stamp into the active layer and follow the same controls |
| Decal sharpness | Layer resolution supersampling 1×/2×/4×; imported images kept native or resampled to 256–4096 |
| Undo | `Ctrl+Z`, whole-layer snapshots restored **byte-for-byte** |
| Model formats | `.glb` / `.gltf` / `.obj` (+ `.mtl` + texture folder). `.stl` is refused on purpose — no UVs, no materials, no paint target |
| Export | DDS (DXT5 + mips, recommended) / DDS32 (uncompressed) / TGA, plus `<vehicle_internal_name>.blk` |
| Official-rule validator | After export: exactly one `.blk`, every texture present, square power-of-two sizes, ASCII-only names, `param:t="camo_skin_tex"` placement, normal maps via `replace_tex`, ... |
| Headless mode | `--selftest` / `--headless --screenshot` for unattended verification and scripted export |

![Custom image decal (top-down evidence frame)](docs/img/screenshot-decal.png)

## Quick start

Requirements: Windows + any D3D11 GPU (NVIDIA / AMD / Intel — the tool enumerates DXGI adapters
and picks the one with most VRAM, avoiding the "silently selects the iGPU" trap).

**Easiest**: double-click `run.bat` — it builds first if `build\thunderskin.exe` is missing.

**Command-line build**: needs Git for Windows (ships g++). In PowerShell, bare `bash` resolves to
the broken WSL stub; use the Git Bash path:

```powershell
& 'C:\Program Files\Git\bin\bash.exe' build.sh app
build\thunderskin.exe
```

**In-window controls**:

- Left drag paints / right drag orbits / **middle drag pans** (`Shift`+right drag on a laptop) /
  wheel zooms / `F` resets the view / `Ctrl+Z` undo / `ESC` quit
- Panning tracks the cursor **1:1 in screen pixels** (in the framing plane) and is limited to what
  is visible: the vehicle can be pushed to the edge of the frame but never out of it, and zooming
  in shrinks the pan range — which is what close-up brush work wants.
- The sidebar is draggable; over it the wheel scrolls the panel instead of zooming, and dragging
  a slider never paints on the model
- Text fields support IME input (the candidate window follows the caret; Chinese typing works)
- Panel: load model, reset view, switch language, brush settings, layer stack, camo, export + validate

## Export: making the skin work in-game

The artifact is loose files in `<game>/UserSkins/<folder>/`: `.dds`/`.tga` textures plus
**exactly one** `<vehicle_internal_name>.blk` (authoritative spec:
<https://wiki.warthunder.com/cdk/creation_camo>):

```
name:t="user"
replace_tex { from:t="us_camo_olive*"      to:t="us_camo_modern_green.tga" }
set_tex     { from:t="m1a1_abrams_body_c*" to:t="m1a1_abrams_body.tga" param:t="camo_skin_tex" }
```

Hard rules (violating them does not fail gracefully — the game ignores the skin or crashes):

- `param:t="camo_skin_tex"` may appear **only** inside `set_tex`; normal maps (`_n`) must go
  through `replace_tex`.
- Textures must be square with edge ∈ {128, 256, 512, 1024, 2048, 4096}; file names are
  lowercase ASCII/digits/underscores only. Illegal material names (common on Chinese community
  models) are folded to legal names and **every rename is listed in the panel**.
- The albedo **alpha channel is the camo mask** (white hides the game's scalable camo, black
  shows it) — which is why colour and mask are painted as separate layers.
- `from:` patterns match the **game's internal texture names**, not our file names. The only
  reliable source is a game-generated template: in War Thunder run Customization →
  **Create Camouflage Example**, then point the panel's "load template .blk" button or
  `--template` at the resulting `template_*` folder. **Without a template the tool guesses**;
  both the validator and the UI mark such output as unverified. Never ship a guessed template
  as a working skin.

Command-line export example:

```bash
./build/thunderskin.exe --headless --export out/skin --fmt dds \
    --vehicle us_p-39 --template "D:/WarThunder/launcher/.../UserSkins/template_us_p_39"
```

## Command-line options

```
usage: thunderskin.exe [options]
  --load <file>           model to open: .glb/.gltf/.obj (default samples/122_三_机.glb)
  --headless              no window
  --frames <n>            frames to render headless (default 1)
  --screenshot <f.png>    write the last frame as PNG
  --export <dir>          write the skin folder (textures + .blk) and validate
  --fmt <dds|dds32|tga>   exported texture format (default dds = DXT5)
  --vehicle <id>          vehicle internal id, i.e. the .blk base name
  --template <dir>        a game-generated UserSkins template folder for the from:
                          patterns (strongly recommended)
  --lang <zh|en>          UI language (default: the system UI language)
  --no-cjk-font           do not bake a Chinese face into the UI font atlas
  --selftest              scripted paint / undo / camo / decal / export / CJK-font
                          regression, exit code 0 = pass
  --paint-demo            stroke across the model, then screenshot (visual proof)
  --log-input             log every wheel-routing decision and text-field character
  --width/--height <px>   window size
  --adapter <n>           DXGI adapter index (default: most VRAM)
  --ui-scroll <px>        force the sidebar scroll offset (screenshot aid)
  --brush-mode <0|1|2>    initial brush mode: colour / mask / decal stamp
  --decal-res <1|2|4>     layer-resolution supersample factor
  --dist/--yaw/--pitch    initial camera pose; --pan-x/--pan-y initial pan in screen
                          pixels; --proj-scale matrix-delivery diagnostic;
                          --no-vsync; --no-ui
```

Full list: `build\thunderskin.exe --help`.

## Verification & tests

After any change, all of these must pass:

```bash
bash build.sh                 # app + the 4 spikes
./build/thunderskin.exe --selftest          # exit 0 = pass
./build/spike1.exe && ./build/spike2.exe && ./build/spike3.exe && ./build/spike4.exe
```

- The spikes are unit tests for the GPU pipeline: spike1 = UV-space rasterization agreement,
  spike2 = byte fidelity, spike3 = BCn/DDS/TGA encoding, spike4 = UV ownership determinism.
- `--headless --screenshot out.png` produces the evidence frame; for Chinese typography use
  `--headless --lang zh --ui-scroll 800 --screenshot out.png` to capture the lower panel.
- `probe_winding` / `probe_cull` are opt-in diagnostics (winding audit / culling convention).
- Every log line is mirrored to `thunderskin.log` in the working directory — the first thing
  to read when something in the window "does nothing".

## Project layout

```
src/app/      entry point, window loop, CLI parsing, EN/ZH string table (ts_locale)
src/core/     arena allocator, row-major M4, basics
src/gfx/      D3D11 device & adapter picking, viewport renderer, hand-written nuklear->D3D11 backend
src/model/    GLB/GLTF/OBJ import (paint targets grouped by baseColorTexture)
src/paint/    BVH picking, brushes/layers/camo/decals, ownership pass, undo
src/tex/      BC1/BC3 encode+decode, DDS/TGA/PNG writers
src/wt/       UserSkins .blk parse/emit, official-rule validator
tests/        spike1-4, probe_winding, probe_cull
vendor/       single-header third-party libs (pinned by SHA-256, see VENDOR.md)
samples/      122_三_机 sample model (glb/obj/mtl/zip + textures; the .stl is a refuse-to-load fixture)
docs/         M0-results.md: all measured findings (environment, every bug's evidence & fix)
build/        binaries and test outputs (safe to delete and rebuild)
out/          evidence screenshots and selftest export folders (safe to delete)
```

## Technical notes (why it looks like this)

- **D3D11, not OpenGL**: the dev machine has no hardware OpenGL (every GL context falls back
  to the 1.1 software renderer), so raylib/glfw/SDL-GL are banned. HLSL is compiled at runtime
  via `d3dcompiler_47.dll` — no shader toolchain needed.
- **Paint targets are grouped by texture, not by mesh part**: 122_三_机's 91 primitives / 256 nodes
  collapse into **14 paint targets** (one image = one atlas = one layer stack).
- **Shared UVs are a property of the atlas, not a bug**: on 122_三_机, 100% of the rocket-launcher
  and track atlases (targets 12/13) is double-mapped by two or more parts, and 22% of the 2048² body
  atlas is too. The ownership pass decides *who wins* a texel; nothing can make
  two surfaces sampling the same texel show different colours. The UI says so explicitly.
- **Byte-exact pipeline**: paint targets are `R8G8B8A8_UNORM` (the `_SRGB` variant introduced
  up to 73 levels of silent colour error in measurements); row convention v=0 = row 0, never
  flipped again at export; untouched textures read back their original bytes.
- **Decal stamps are CPU-rasterized**: every GPU-path stage (auto LOD, scissor, ownership)
  empirically failed on multi-primitive wing regions; the per-texel CPU path trades some speed
  for fully deterministic shape correctness.
- **UTF-8 internally, UTF-16 at every Win32 boundary**: CJK paths, file names and UI text work
  end-to-end (all verified, see docs).
- Full measured records: [`docs/M0-results.md`](docs/M0-results.md); the contributor checklist
  of "silent failure" constraints: [`AGENTS.md`](AGENTS.md).

## Known limitations

- No redo; undo stores whole-layer snapshots (up to ~134 MB at 2048² × 8 levels), not rects.
- The layer stack is capped at 8 layers with a fixed composite order
  (base → camo → layers → mask); no arbitrary blend modes.
- No drag/scale/rotate gizmo for decals — size and opacity follow the brush sliders.
- DDS encoding is single-threaded; 4096² takes seconds.
- Without `--template` / a loaded game template, the `.blk` `from:` patterns are synthesized
  (and clearly marked unverified).
- PNG is preview-only — the official docs do not list it as an accepted game format, so it is
  never referenced from a `.blk`.

## Third-party code

All vendored as single-header libraries pinned by SHA-256 (see
[`vendor/VENDOR.md`](vendor/VENDOR.md)): nuklear (public domain), cgltf (MIT),
stb_image / stb_image_write (MIT/public domain), rgbcx (MIT or Boost, dual).
No GPL/AGPL code is allowed in this tree; no game assets are ever bundled (Gaijin ToS).
