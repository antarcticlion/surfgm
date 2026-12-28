cmake_minimum_required(VERSION 3.16)
project(surfgm_r1 VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_library(surfgm_core STATIC
    src/engine/sf2_parser.cpp
    src/engine/bank_resolver.cpp
    src/engine/surf_engine.cpp
    src/protocol/lcd_display.cpp
    src/protocol/midi_protocol.cpp
    src/dsp/system_fx.cpp
    src/dsp/synth_pipeline.cpp
    src/gui/surf_panel.cpp
    src/cli/smf_player.cpp
)
target_include_directories(surfgm_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(MSVC)
    target_compile_options(surfgm_core PRIVATE /W4)
else()
    target_compile_options(surfgm_core PRIVATE -Wall -Wextra -Werror)
endif()

add_library(SURFGM_R1 MODULE
    src/vst3/surf_vst3.cpp
    src/gui/surf_plug_view.cpp
)
target_link_libraries(SURFGM_R1 PRIVATE surfgm_core)
if(WIN32)
    target_link_libraries(SURFGM_R1 PRIVATE gdi32 user32)
    set_target_properties(SURFGM_R1 PROPERTIES
        PREFIX ""
        SUFFIX ".vst3"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/SURFGM_R1.vst3/Contents/x86_64-win"
    )
else()
    find_package(X11 REQUIRED)
    target_compile_definitions(SURFGM_R1 PRIVATE SURFGM_ENABLE_X11=1)
    target_include_directories(SURFGM_R1 PRIVATE ${X11_INCLUDE_DIR})
    target_link_libraries(SURFGM_R1 PRIVATE ${X11_LIBRARIES} Xext dl pthread)
    set_target_properties(SURFGM_R1 PROPERTIES
        PREFIX ""
        SUFFIX ".so"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/SURFGM_R1.vst3/Contents/x86_64-linux"
    )
    target_compile_options(SURFGM_R1 PRIVATE -Wall -Wextra -Werror -fvisibility=hidden)
endif()

add_executable(surfgm_render src/cli/surfgm_render.cpp)
target_link_libraries(surfgm_render PRIVATE surfgm_core)
if(NOT MSVC)
    target_compile_options(surfgm_render PRIVATE -Wall -Wextra -Werror)
endif()

enable_testing()
find_package(Threads REQUIRED)

add_executable(test_engine tests/test_engine.cpp)
target_link_libraries(test_engine PRIVATE surfgm_core Threads::Threads)
add_test(NAME Phase1_Engine COMMAND test_engine)

add_executable(test_protocol tests/test_protocol.cpp)
target_link_libraries(test_protocol PRIVATE surfgm_core)
add_test(NAME Phase2_Protocol COMMAND test_protocol)

add_executable(test_dsp tests/test_dsp.cpp)
target_link_libraries(test_dsp PRIVATE surfgm_core)
add_test(NAME Phase3_DSP COMMAND test_dsp)

add_executable(test_smf_regression tests/test_smf_regression.cpp)
target_link_libraries(test_smf_regression PRIVATE surfgm_core)
add_dependencies(test_smf_regression surfgm_render)
add_test(NAME Phase6_SmfRegression COMMAND test_smf_regression $<TARGET_FILE:surfgm_render>)

if(UNIX AND NOT APPLE)
    add_executable(test_vst3_host tests/test_vst3_host.cpp)
    target_link_libraries(test_vst3_host PRIVATE dl)
    add_dependencies(test_vst3_host SURFGM_R1)
    add_test(NAME Phase4_VST3Host COMMAND test_vst3_host
        "${CMAKE_BINARY_DIR}/SURFGM_R1.vst3/Contents/x86_64-linux/SURFGM_R1.so")

    add_executable(test_gui tests/test_gui.cpp)
    target_compile_definitions(test_gui PRIVATE SURFGM_ENABLE_X11=1)
    target_link_libraries(test_gui PRIVATE surfgm_core ${X11_LIBRARIES} dl pthread)
    add_dependencies(test_gui SURFGM_R1)
    add_test(NAME Phase5_GUI COMMAND test_gui
        "${CMAKE_BINARY_DIR}/SURFGM_R1.vst3/Contents/x86_64-linux/SURFGM_R1.so")
endif()
