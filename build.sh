#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${ROOT_DIR}/build"
VST3_BIN_DIR="${BUILD_DIR}/SURFGM_R1.vst3/Contents/x86_64-linux"
mkdir -p "${BUILD_DIR}" "${VST3_BIN_DIR}"

CXX="${CXX:-g++}"
CXXFLAGS="-std=c++20 -O2 -fPIC -Wall -Wextra -Werror -pthread -I${ROOT_DIR}/src"

echo "[SURFGM_R1] Compiling core + GUI + VST3 + SMF objects in parallel (v1.0.0)..."
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/engine/sf2_parser.cpp"       -o "${BUILD_DIR}/sf2_parser.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/engine/bank_resolver.cpp"    -o "${BUILD_DIR}/bank_resolver.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/engine/surf_engine.cpp"      -o "${BUILD_DIR}/surf_engine.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/protocol/lcd_display.cpp"    -o "${BUILD_DIR}/lcd_display.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/protocol/midi_protocol.cpp"  -o "${BUILD_DIR}/midi_protocol.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/dsp/system_fx.cpp"           -o "${BUILD_DIR}/system_fx.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/dsp/synth_pipeline.cpp"      -o "${BUILD_DIR}/synth_pipeline.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/gui/surf_panel.cpp"          -o "${BUILD_DIR}/surf_panel.o" &
"${CXX}" ${CXXFLAGS} -c "${ROOT_DIR}/src/cli/smf_player.cpp"          -o "${BUILD_DIR}/smf_player.o" &
"${CXX}" ${CXXFLAGS} -fvisibility=hidden -c "${ROOT_DIR}/src/vst3/surf_vst3.cpp" -o "${BUILD_DIR}/surf_vst3.o" &
"${CXX}" ${CXXFLAGS} -fvisibility=hidden -DSURFGM_ENABLE_X11=1 -c "${ROOT_DIR}/src/gui/surf_plug_view.cpp" -o "${BUILD_DIR}/surf_plug_view.o" &
wait

CORE_OBJS=(
    "${BUILD_DIR}/sf2_parser.o"
    "${BUILD_DIR}/bank_resolver.o"
    "${BUILD_DIR}/surf_engine.o"
    "${BUILD_DIR}/lcd_display.o"
    "${BUILD_DIR}/midi_protocol.o"
    "${BUILD_DIR}/system_fx.o"
    "${BUILD_DIR}/synth_pipeline.o"
)

echo "[SURFGM_R1] Linking VST3 bundle, CLI renderer, and 6 test suites..."
"${CXX}" -shared -Wl,--no-undefined \
    "${BUILD_DIR}/surf_vst3.o" "${BUILD_DIR}/surf_plug_view.o" "${BUILD_DIR}/surf_panel.o" "${CORE_OBJS[@]}" \
    -lX11 -lXext -ldl -pthread -o "${VST3_BIN_DIR}/SURFGM_R1.so" &

"${CXX}" ${CXXFLAGS} "${ROOT_DIR}/src/cli/surfgm_render.cpp" \
    "${BUILD_DIR}/smf_player.o" "${BUILD_DIR}/surf_panel.o" "${CORE_OBJS[@]}" \
    -o "${BUILD_DIR}/surfgm_render" &

"${CXX}" ${CXXFLAGS} "${ROOT_DIR}/tests/test_engine.cpp" "${CORE_OBJS[@]}" -o "${BUILD_DIR}/test_engine" &
"${CXX}" ${CXXFLAGS} "${ROOT_DIR}/tests/test_protocol.cpp" "${CORE_OBJS[@]}" -o "${BUILD_DIR}/test_protocol" &
"${CXX}" ${CXXFLAGS} "${ROOT_DIR}/tests/test_dsp.cpp" "${CORE_OBJS[@]}" -o "${BUILD_DIR}/test_dsp" &
"${CXX}" ${CXXFLAGS} "${ROOT_DIR}/tests/test_vst3_host.cpp" -ldl -o "${BUILD_DIR}/test_vst3_host" &
"${CXX}" ${CXXFLAGS} -DSURFGM_ENABLE_X11=1 "${ROOT_DIR}/tests/test_gui.cpp" "${BUILD_DIR}/surf_panel.o" -lX11 -lXext -ldl -pthread -o "${BUILD_DIR}/test_gui" &
"${CXX}" ${CXXFLAGS} "${ROOT_DIR}/tests/test_smf_regression.cpp" "${BUILD_DIR}/smf_player.o" "${CORE_OBJS[@]}" -o "${BUILD_DIR}/test_smf_regression" &
wait

echo "[SURFGM_R1] Running Phase 1 tests..."
"${BUILD_DIR}/test_engine"

echo "[SURFGM_R1] Running Phase 2 tests..."
"${BUILD_DIR}/test_protocol"

echo "[SURFGM_R1] Running Phase 3 tests..."
"${BUILD_DIR}/test_dsp"

echo "[SURFGM_R1] Running Phase 4 headless VST3 host tests..."
"${BUILD_DIR}/test_vst3_host" "${VST3_BIN_DIR}/SURFGM_R1.so"

echo "[SURFGM_R1] Running Phase 5 GUI & X11 IPlugView tests..."
if command -v xvfb-run >/dev/null 2>&1; then
    xvfb-run -a "${BUILD_DIR}/test_gui" "${VST3_BIN_DIR}/SURFGM_R1.so"
else
    "${BUILD_DIR}/test_gui" "${VST3_BIN_DIR}/SURFGM_R1.so"
fi

echo "[SURFGM_R1] Running Phase 6 SMF regression & CLI tests..."
"${BUILD_DIR}/test_smf_regression" "${BUILD_DIR}/surfgm_render"

echo "[SURFGM_R1] === ALL PHASE 1..6 TESTS & ARTIFACTS VERIFIED ==="
