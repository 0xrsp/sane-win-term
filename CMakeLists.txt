cmake_minimum_required(VERSION 3.29)
project(sane-win-term VERSION 0.3.0 LANGUAGES C CXX RC)

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    message(FATAL_ERROR "Build with clang-cl (see CMakePresets.json)")
endif()

# Standalone: sane-term.exe + the tests. As a subproject (add_subdirectory from a host, DESIGN.md §13): the library
# target `sane_term` only (+ sane-term-broker, built when the host depends on it).
option(SANE_TERM_BUILD_APP "Build sane-term.exe" ${PROJECT_IS_TOP_LEVEL})
option(SANE_TERM_BUILD_TESTS "Build sane-term-tests.exe (needs the app: broker tests)" ${PROJECT_IS_TOP_LEVEL})

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
if(PROJECT_IS_TOP_LEVEL)    # a host picks the CRT (static, like ours, or the link fails on the mismatch)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
endif()
set(ST_DIR ${CMAKE_CURRENT_SOURCE_DIR})

# Compile flags for all our code (baseline x86-64-v2, the Windows 11 24H2 floor), never propagated to a host.
add_library(sane_flags INTERFACE)
target_compile_options(sane_flags INTERFACE /EHs-c- /GR- /clang:-march=x86-64-v2 /clang:-mtune=generic /utf-8 /Zc:__cplusplus
    /guard:cf /Brepro)
target_compile_definitions(sane_flags INTERFACE
    _HAS_EXCEPTIONS=0 WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
target_include_directories(sane_flags INTERFACE ${ST_DIR}/src ${ST_DIR}/include)
# Hardening of our exes: Control Flow Guard, CET shadow-stack compatible, static imports from System32 only
# (LOAD_LIBRARY_SEARCH_SYSTEM32), reproducible output (no timestamps). A host links with its own options.
add_library(sane_exe_flags INTERFACE)
target_link_options(sane_exe_flags INTERFACE /guard:cf /CETCOMPAT /DEPENDENTLOADFLAG:0x800 /Brepro)

add_library(sane_warnings INTERFACE)
target_compile_options(sane_warnings INTERFACE /W4 -Wno-missing-field-initializers -Wno-unused-parameter)

# Dear ImGui, docking branch: the host's `imgui` target when it has one (same version, IMGUI_USE_WCHAR32), else ours
# (vendored, warnings off). 32-bit ImWchar: any Unicode scalar can be a glyph.
if(NOT TARGET imgui)
    set(IMGUI_DIR ${ST_DIR}/third_party/imgui)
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
    target_link_libraries(imgui PRIVATE sane_flags)
endif()

# libzcomms (third_party/libzcomms, git submodule): the shared core / text / fs / os / ui code. A host that already
# has it (same submodule) keeps its own copy; otherwise it's added here, after `imgui` so zc_ui builds against ours.
# Only the areas we use are linked (not `zcomms`: its term / pty areas are ours, in src/term and src/pty).
if(NOT TARGET zc_core)
    add_subdirectory(${ST_DIR}/third_party/libzcomms ${CMAKE_CURRENT_BINARY_DIR}/libzcomms EXCLUDE_FROM_ALL)
endif()

# Core: everything that isn't UI (shared by the library, the exes and the tests). One directory per area, picked up
# by glob so parallel work on different areas never touches this file.
set(ST_CORE_DIRS term pty shell config)
set(ST_CORE_GLOBS "")
foreach(dir ${ST_CORE_DIRS})
    list(APPEND ST_CORE_GLOBS ${ST_DIR}/src/${dir}/*.cpp)
endforeach()
file(GLOB ST_CORE_SRC CONFIGURE_DEPENDS ${ST_CORE_GLOBS})
add_library(sane_core STATIC ${ST_CORE_SRC})
target_link_libraries(sane_core PRIVATE sane_flags sane_warnings)
target_link_libraries(sane_core PUBLIC zc_core zc_text zc_fs zc_os advapi32 shell32 ole32)

# The library hosts link (sane_term.h): the terminal UI, every src/ui/*.cpp. Only include/ is public.
file(GLOB ST_UI_SRC CONFIGURE_DEPENDS ${ST_DIR}/src/ui/*.cpp)
add_library(sane_term STATIC ${ST_UI_SRC})
target_include_directories(sane_term PUBLIC ${ST_DIR}/include)
target_link_libraries(sane_term PUBLIC sane_core zc_ui imgui PRIVATE sane_flags sane_warnings)
target_link_libraries(sane_term PUBLIC comdlg32 shell32 ole32)

# The elevated helper on its own, for hosts that shouldn't run their own exe elevated (set_broker_exe). Links the
# core only: no UI in the elevated process.
add_executable(sane-term-broker WIN32 ${ST_DIR}/src/broker/main_broker.cpp ${ST_DIR}/src/broker/broker.rc)
target_link_libraries(sane-term-broker PRIVATE sane_core sane_flags sane_warnings sane_exe_flags)
target_link_options(sane-term-broker PRIVATE /MANIFEST:NO)
set_source_files_properties(${ST_DIR}/src/broker/broker.rc PROPERTIES OBJECT_DEPENDS
    "${ST_DIR}/src/app/app.manifest;${ST_DIR}/src/version.h")
if(NOT PROJECT_IS_TOP_LEVEL)
    set_target_properties(sane-term-broker PROPERTIES EXCLUDE_FROM_ALL ON)
endif()

# Extra build pieces: one cmake/*.cmake each, so areas don't edit this file.
file(GLOB ST_EXTRA_CMAKE CONFIGURE_DEPENDS ${ST_DIR}/cmake/*.cmake)
foreach(f ${ST_EXTRA_CMAKE})
    include(${f})
endforeach()

if(SANE_TERM_BUILD_APP)
    # Self-updater (standalone GUI only: never linked into sane_core / sane_term; embedded hosts handle their own
    # updates and do not initialize third_party/libextupdate). Reuses zc_core from libzcomms added above.
    add_subdirectory(${ST_DIR}/third_party/libextupdate ${CMAKE_CURRENT_BINARY_DIR}/libextupdate EXCLUDE_FROM_ALL)

    # .rc files aren't dependency-scanned: rebuild when the embedded files change.
    set_source_files_properties(${ST_DIR}/src/app/gui.rc PROPERTIES OBJECT_DEPENDS
        "${ST_DIR}/src/app/app.manifest;${ST_DIR}/src/app/sane-term.ico;${ST_DIR}/third_party/inter/Inter-Regular.ttf;${ST_DIR}/src/version.h")

    # sane-term.exe: the standalone host, every src/app/*.cpp.
    file(GLOB ST_GUI_SRC CONFIGURE_DEPENDS ${ST_DIR}/src/app/*.cpp)
    add_executable(sane-term WIN32 ${ST_GUI_SRC} ${ST_DIR}/src/app/gui.rc)
    target_link_libraries(sane-term PRIVATE sane_term extupdate sane_flags sane_warnings sane_exe_flags
        d3d11 dxgi dwmapi windowscodecs)
    target_link_options(sane-term PRIVATE /MANIFEST:NO)
    # GUI- and updater-only DLLs load on first use, after wWinMain restricted the DLL search (zc/harden.h): the
    # --pty-broker mode never loads them.
    target_link_options(sane-term PRIVATE /DELAYLOAD:d3d11.dll /DELAYLOAD:dwmapi.dll /DELAYLOAD:d3dcompiler_47.dll
        /DELAYLOAD:winhttp.dll /DELAYLOAD:version.dll)
    target_link_libraries(sane-term PRIVATE delayimp)
endif()

if(SANE_TERM_BUILD_TESTS AND SANE_TERM_BUILD_APP)
    # Tests (console runner; links the core only, never the UI).
    file(GLOB ST_TEST_SRC CONFIGURE_DEPENDS ${ST_DIR}/tests/*.cpp)
    add_executable(sane-term-tests ${ST_TEST_SRC})
    target_include_directories(sane-term-tests PRIVATE ${ST_DIR}/tests)
    target_link_libraries(sane-term-tests PRIVATE sane_core zc_test sane_flags sane_warnings sane_exe_flags)
    # The broker tests start the GUI exe and sane-term-broker.exe with --pty-broker (non-elevated).
    add_dependencies(sane-term-tests sane-term sane-term-broker)
    target_compile_definitions(sane-term-tests PRIVATE ST_GUI_EXE="$<TARGET_FILE:sane-term>"
        ST_BROKER_EXE="$<TARGET_FILE:sane-term-broker>")
endif()
