#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${ROOT_DIR}/build-win64"
VST3_BIN_DIR="${BUILD_DIR}/SURFGM_R1.vst3/Contents/x86_64-win"
mkdir -p "${BUILD_DIR}" "${VST3_BIN_DIR}"

CXX="${MINGW_CXX:-x86_64-w64-mingw32-g++}"
if ! command -v "${CXX}" >/dev/null 2>&1; then
    echo "[ERROR] MinGW-w64 cross-compiler '${CXX}' not found."
    echo "Install on Ubuntu/WSL2 with: sudo apt-get install g++-mingw-w64-x86-64"
    exit 1
fi

CXXFLAGS="-std=c++20 -O2 -Wall -Wextra -Werror -D_WIN32 -DUNICODE -D_UNICODE -I${ROOT_DIR}/src"
LDFLAGS="-static -static-libgcc -static-libstdc++"

echo "[SURFGM_R1] Cross-compiling core + GUI objects for Windows x64..."
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/engine/sf2_parser.cpp"       -o "${BUILD_DIR}/sf2_parser.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/engine/bank_resolver.cpp"    -o "${BUILD_DIR}/bank_resolver.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/engine/surf_engine.cpp"      -o "${BUILD_DIR}/surf_engine.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/protocol/lcd_display.cpp"    -o "${BUILD_DIR}/lcd_display.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/protocol/midi_protocol.cpp"  -o "${BUILD_DIR}/midi_protocol.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/dsp/system_fx.cpp"           -o "${BUILD_DIR}/system_fx.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/dsp/synth_pipeline.cpp"      -o "${BUILD_DIR}/synth_pipeline.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/gui/surf_panel.cpp"          -o "${BUILD_DIR}/surf_panel.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/cli/smf_player.cpp"          -o "${BUILD_DIR}/smf_player.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/vst3/surf_vst3.cpp"          -o "${BUILD_DIR}/surf_vst3.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/gui/surf_plug_view.cpp"      -o "${BUILD_DIR}/surf_plug_view.o" &
wait

CORE_OBJS=(
    "${BUILD_DIR}/sf2_parser.o"
    "${BUILD_DIR}/bank_resolver.o"
    "${BUILD_DIR}/surf_engine.o"
    "${BUILD_DIR}/lcd_display.o"
    "${BUILD_DIR}/midi_protocol.o"
    "${BUILD_DIR}/system_fx.o"
    "${BUILD_DIR}/synth_pipeline.o"
    "${BUILD_DIR}/surf_panel.o"
)

# Application icon (packaging/icon_hyo.ico) embedded via windres.
WINDRES="$(echo "${CXX}" | sed 's/g++/windres/')"
if ! command -v "${WINDRES}" >/dev/null 2>&1; then
    WINDRES="x86_64-w64-mingw32-windres"
fi
echo "[SURFGM_R1] Compiling icon resource (packaging/surfgm.rc)..."
"${WINDRES}" -I "${ROOT_DIR}/packaging" "${ROOT_DIR}/packaging/surfgm.rc" -o "${BUILD_DIR}/surfgm_icon.o"

echo "[SURFGM_R1] Building Windows x64 VST3 bundle (SURFGM_R1.vst3)..."
"${CXX}" -shared ${LDFLAGS} \
    "${BUILD_DIR}/surf_vst3.o" "${BUILD_DIR}/surf_plug_view.o" "${BUILD_DIR}/surfgm_icon.o" "${CORE_OBJS[@]}" \
    -lgdi32 -luser32 -lkernel32 -o "${VST3_BIN_DIR}/SURFGM_R1.vst3"

echo "[SURFGM_R1] Building Windows x64 CLI renderer (surfgm_render.exe)..."
"${CXX}" ${CXXFLAGS} ${LDFLAGS} \
    "${ROOT_DIR}/src/cli/surfgm_render.cpp" "${BUILD_DIR}/smf_player.o" "${BUILD_DIR}/surfgm_icon.o" "${CORE_OBJS[@]}" \
    -o "${BUILD_DIR}/surfgm_render.exe"

echo "[SURFGM_R1] Windows x64 build complete:"
echo "  VST3 : ${VST3_BIN_DIR}/SURFGM_R1.vst3"
echo "  CLI  : ${BUILD_DIR}/surfgm_render.exe"
