cmake_minimum_required(VERSION 3.29)
project(sane-win-term LANGUAGES C CXX RC)

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    message(FATAL_ERROR "Build with clang-cl (see CMakePresets.json)")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")

# Common flags for all our targets (baseline x86-64-v2, the Windows 11 24H2 floor).
add_library(st_flags INTERFACE)
target_compile_options(st_flags INTERFACE /EHs-c- /GR- /clang:-march=x86-64-v2 /clang:-mtune=generic /utf-8 /Zc:__cplusplus)
target_compile_definitions(st_flags INTERFACE
    _HAS_EXCEPTIONS=0 WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
# Hardening: Control Flow Guard, CET shadow-stack compatible, static imports from System32 only
# (LOAD_LIBRARY_SEARCH_SYSTEM32), reproducible output (no timestamps).
target_compile_options(st_flags INTERFACE /guard:cf /Brepro)
target_link_options(st_flags INTERFACE /guard:cf /CETCOMPAT /DEPENDENTLOADFLAG:0x800 /Brepro)

add_library(st_warnings INTERFACE)
target_compile_options(st_warnings INTERFACE /W4 -Wno-missing-field-initializers -Wno-unused-parameter)

# Dear ImGui, docking branch (vendored, warnings off). 32-bit ImWchar: any Unicode scalar can be a glyph.
set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/third_party/imgui)
add_library(imgui STATIC
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
    ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
target_include_directories(imgui SYSTEM PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS IMGUI_DISABLE_DEMO_WINDOWS IMGUI_USE_WCHAR32)
target_compile_definitions(imgui PRIVATE IMGUI_IMPL_WIN32_DISABLE_GAMEPAD)    # no LoadLibrary of xinput
target_compile_options(imgui PRIVATE /W0)
target_link_libraries(imgui PRIVATE st_flags)

# Core: everything that isn't UI (shared by the GUI and the tests). One directory per area, picked up by glob so
# parallel work on different areas never touches this file.
set(ST_CORE_DIRS core term pty shell config)
set(ST_CORE_GLOBS "")
foreach(dir ${ST_CORE_DIRS})
    list(APPEND ST_CORE_GLOBS src/${dir}/*.cpp)
endforeach()
file(GLOB ST_CORE_SRC CONFIGURE_DEPENDS ${ST_CORE_GLOBS})
add_library(sane_core STATIC ${ST_CORE_SRC})
target_include_directories(sane_core PUBLIC src)
target_link_libraries(sane_core PUBLIC st_flags PRIVATE st_warnings)
target_link_libraries(sane_core PUBLIC advapi32 shell32 ole32)

# Extra build pieces: one cmake/*.cmake each, so areas don't edit this file.
file(GLOB ST_EXTRA_CMAKE CONFIGURE_DEPENDS cmake/*.cmake)
foreach(f ${ST_EXTRA_CMAKE})
    include(${f})
endforeach()

# .rc files aren't dependency-scanned: rebuild when the embedded files change.
set_source_files_properties(src/app/gui.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/app/app.manifest;${CMAKE_SOURCE_DIR}/src/app/sane-term.ico;${CMAKE_SOURCE_DIR}/third_party/inter/Inter-Regular.ttf")

# GUI: every src/app/*.cpp.
file(GLOB ST_GUI_SRC CONFIGURE_DEPENDS src/app/*.cpp)
add_executable(sane-term WIN32 ${ST_GUI_SRC} src/app/gui.rc)
target_link_libraries(sane-term PRIVATE sane_core imgui st_flags st_warnings d3d11 dxgi dwmapi comdlg32 shell32 ole32 windowscodecs)
target_link_options(sane-term PRIVATE /MANIFEST:NO)
# GUI-only DLLs load on first use, after wWinMain restricted the DLL search (hardening.cpp): the --pty-broker mode
# never loads them.
target_link_options(sane-term PRIVATE /DELAYLOAD:d3d11.dll /DELAYLOAD:dwmapi.dll /DELAYLOAD:d3dcompiler_47.dll)
target_link_libraries(sane-term PRIVATE delayimp)

# Tests (console runner; links the core only, never the GUI).
file(GLOB ST_TEST_SRC CONFIGURE_DEPENDS tests/*.cpp)
add_executable(sane-term-tests ${ST_TEST_SRC})
target_include_directories(sane-term-tests PRIVATE tests)
target_link_libraries(sane-term-tests PRIVATE sane_core st_flags st_warnings)
# The broker tests start the GUI exe with --pty-broker (non-elevated).
add_dependencies(sane-term-tests sane-term)
target_compile_definitions(sane-term-tests PRIVATE ST_GUI_EXE="$<TARGET_FILE:sane-term>")
