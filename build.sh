#!/bin/bash
# ThunderSkin build.
#
# This machine has gcc/g++ 16.2 in PATH (verified) but no make, cmake, ninja or
# meson (also verified), so the build is a plain compiler invocation. If the
# project outgrows this, add cmake -- do not hand-roll a dependency tracker here.
cd "$(dirname "$0")" || exit 1
mkdir -p build

CXX="g++"
CXXFLAGS="-std=c++17 -fno-exceptions -fno-rtti -O2 -g0 -Wall -Wno-unused-function -Wno-sign-compare -finput-charset=UTF-8 -fexec-charset=UTF-8 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_CRT_SECURE_NO_WARNINGS"
# imm32: the IME composition/candidate window placement in ts_window.cpp.
# The charset flags are not decoration: the UI string table is UTF-8 source and the
# app's text currency is UTF-8 bytes. If either flag were dropped on a toolchain with
# different defaults, Chinese labels would compile fine and print the wrong thing.
LIBS="-ld3d11 -ldxgi -ld3dcompiler -luser32 -lgdi32 -lkernel32 -lole32 -lshell32 -lcomdlg32 -limm32 -static -static-libgcc"

GFX="src/gfx/ts_d3d.cpp"
MODEL="src/model/ts_mesh.cpp src/model/ts_cgltf.cpp"
STB="src/tex/ts_stb.cpp"

targets="app spike1 spike2 spike3 spike4"
[ -n "$1" ] && targets="$1"

rc=0
for t in $targets; do
  case "$t" in
    spike1) out=build/spike1.exe; srcs="tests/spike1_coverage.cpp $GFX $MODEL $STB" ;;
    spike2) out=build/spike2.exe; srcs="tests/spike2_roundtrip.cpp $GFX $MODEL $STB src/tex/ts_encode.cpp src/tex/ts_rgbcx.cpp" ;;
    spike3) out=build/spike3.exe; srcs="tests/spike3_dds.cpp $STB src/tex/ts_encode.cpp src/tex/ts_rgbcx.cpp" ;;
    spike4) out=build/spike4.exe; srcs="tests/spike4_ownership.cpp $GFX $MODEL $STB src/tex/ts_encode.cpp src/tex/ts_rgbcx.cpp" ;;
    # Diagnostics, opt-in: `bash build.sh probe_winding` / `probe_cull`. CPU-only winding
    # audit of any loadable model, and the empirical D3D front-face convention check that
    # located bug #15 (beauty pass rendering spec-wound models inside-out).
    probe_winding) out=build/probe_winding.exe; srcs="tests/probe_winding.cpp $MODEL $STB" ;;
    probe_cull)    out=build/probe_cull.exe;    srcs="tests/probe_cull.cpp $GFX" ;;
    app)    out=build/thunderskin.exe
            srcs="src/app/ts_app.cpp src/app/ts_window.cpp src/app/ts_locale.cpp src/gfx/ts_view.cpp src/gfx/ts_d3d.cpp src/gfx/ts_nk_d3d11.cpp src/paint/ts_paint.cpp src/paint/ts_bvh.cpp src/wt/ts_wt.cpp src/tex/ts_encode.cpp src/tex/ts_rgbcx.cpp $MODEL $STB src/tex/ts_stbw.cpp" ;;
    *)      echo "unknown target: $t"; rc=1; continue ;;
  esac
  echo "== $t"
  # shellcheck disable=SC2086
  $CXX $CXXFLAGS $srcs -o "$out" $LIBS || { rc=1; continue; }
  echo "   -> $out ($(stat -c%s "$out") bytes)"
done
exit $rc
