cmake_minimum_required(VERSION 3.16)
cmake_policy(SET CMP0091 NEW)
project(goat_equalizer VERSION 0.2.0 LANGUAGES C CXX)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---- Pure ISO C11 DSP Core (zero external dependencies) ----
add_library(goat_dsp STATIC
    core/dsp/src/goat_eq.c
    core/dsp/src/goat_neural_warmth.c
    core/dsp/src/goat_comp.c
    core/dsp/src/goat_limiter.c
    core/dsp/src/goat_chain.c
)
target_include_directories(goat_dsp PUBLIC core/dsp/include)

if(MSVC)
    target_compile_options(goat_dsp PRIVATE /W4 /WX /O2 /fp:precise)
    target_compile_definitions(goat_dsp PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(goat_dsp PRIVATE -Wall -Wextra -Wpedantic -Werror -O3)
    target_link_libraries(goat_dsp PUBLIC m)
endif()

# ---- Lock-Free Shared Memory IPC (Windows + Linux) ----
add_library(goat_ipc STATIC
    core/ipc/src/goat_ipc.c
)
target_include_directories(goat_ipc PUBLIC core/ipc/include)
target_link_libraries(goat_ipc PUBLIC goat_dsp)

if(MSVC)
    target_compile_options(goat_ipc PRIVATE /W4 /WX /O2)
    target_compile_definitions(goat_ipc PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(goat_ipc PRIVATE -Wall -Wextra -Wpedantic -Werror -O3)
    target_link_libraries(goat_ipc PUBLIC rt)
endif()

# ---- Offline WAV CLI Tool ----
add_executable(goat-wav core/tests/goat_wav.c)
target_link_libraries(goat-wav PRIVATE goat_dsp)
if(MSVC)
    target_compile_options(goat-wav PRIVATE /W4 /WX /O2)
    target_compile_definitions(goat-wav PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(goat-wav PRIVATE -Wall -Wextra -Wpedantic -Werror -O3)
endif()

# ---- OS Audio Backends ----
if(WIN32)
    # Windows Audio Processing Object (COM DLL linking pure C11 DSP + IPC)
    add_library(GoatEqualizerAPO SHARED
        backends/windows-apo/goat_apo.cpp
        backends/windows-apo/goat_apo.def
    )
    target_link_libraries(GoatEqualizerAPO PRIVATE
        goat_dsp
        goat_ipc
        ole32
        uuid
        advapi32
    )
    if(MSVC)
        target_compile_options(GoatEqualizerAPO PRIVATE /W4 /O2 /EHsc)
        target_compile_definitions(GoatEqualizerAPO PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    endif()

    # Windows APO Device Enumerator & Safe Installer/Uninstaller CLI
    add_executable(goat-apo-ctl
        backends/windows-apo/goat_apo_ctl.cpp
    )
    target_link_libraries(goat-apo-ctl PRIVATE
        ole32
        uuid
        advapi32
        shell32
    )
    if(MSVC)
        target_compile_options(goat-apo-ctl PRIVATE /W4 /O2 /EHsc)
        target_compile_definitions(goat-apo-ctl PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    endif()
elseif(UNIX AND NOT APPLE)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(PIPEWIRE QUIET libpipewire-0.3)
    endif()
    if(PIPEWIRE_FOUND)
        add_executable(goat-pipewire-daemon backends/linux-pipewire/goat_pipewire.c)
        target_include_directories(goat-pipewire-daemon PRIVATE ${PIPEWIRE_INCLUDE_DIRS})
        target_link_libraries(goat-pipewire-daemon PRIVATE goat_dsp goat_ipc ${PIPEWIRE_LIBRARIES})
        target_compile_options(goat-pipewire-daemon PRIVATE -Wall -Wextra -O3 ${PIPEWIRE_CFLAGS_OTHER})
    else()
        message(STATUS "libpipewire-0.3 not found: skipping goat-pipewire-daemon (install libpipewire-0.3-dev on Linux)")
    endif()
endif()

# ---- Unit Tests & Real-Time Benchmark ----
enable_testing()
add_executable(test_goat_dsp core/tests/test_dsp.c)
target_link_libraries(test_goat_dsp PRIVATE goat_dsp goat_ipc)
if(MSVC)
    target_compile_options(test_goat_dsp PRIVATE /W4 /WX /O2)
    target_compile_definitions(test_goat_dsp PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(test_goat_dsp PRIVATE -Wall -Wextra -Wpedantic -Werror -O3)
endif()
add_test(NAME goat_dsp_suite COMMAND test_goat_dsp)
