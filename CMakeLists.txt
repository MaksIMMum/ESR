cmake_minimum_required(VERSION 3.16.0)

if(ESR_BUILD_DESKTOP OR NOT DEFINED ENV{IDF_PATH})
    project(ESR C CXX)
    set(CMAKE_C_STANDARD 11)
    set(CMAKE_C_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)

    message(STATUS "Configuring ESR for Native Desktop target (C11 / C++17)...")

    include_directories(
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/platform/desktop
    )

    file(GLOB_RECURSE CORE_SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.cpp
    )

    add_executable(esr_desktop
        ${CMAKE_CURRENT_SOURCE_DIR}/platform/desktop/main.cpp
        ${CORE_SOURCES}
    )
    target_compile_options(esr_desktop PRIVATE -Wall -Wextra -O2)
    target_link_libraries(esr_desktop PRIVATE m)

    # -------------------------------------------------------------
    # Automated Tests
    # -------------------------------------------------------------
    enable_testing()

    add_executable(test_esr_math
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_esr_math.cpp
    )
    target_compile_options(test_esr_math PRIVATE -Wall -Wextra -O2)
    target_link_libraries(test_esr_math PRIVATE m)
    add_test(NAME test_esr_math COMMAND test_esr_math)

    add_executable(test_esr_pipeline
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_esr_pipeline.cpp
        ${CORE_SOURCES}
    )
    target_compile_options(test_esr_pipeline PRIVATE -Wall -Wextra -O2)
    target_link_libraries(test_esr_pipeline PRIVATE m)
    add_test(NAME test_esr_pipeline COMMAND test_esr_pipeline)

    add_executable(test_esr_raster
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_esr_raster.cpp
        ${CORE_SOURCES}
    )
    target_compile_options(test_esr_raster PRIVATE -Wall -Wextra -O2)
    target_link_libraries(test_esr_raster PRIVATE m)
    add_test(NAME test_esr_raster COMMAND test_esr_raster)

    add_executable(test_esr_mesh
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_esr_mesh.cpp
        ${CORE_SOURCES}
    )
    target_compile_options(test_esr_mesh PRIVATE -Wall -Wextra -O2)
    target_link_libraries(test_esr_mesh PRIVATE m)
    add_test(NAME test_esr_mesh COMMAND test_esr_mesh)

    add_executable(test_esr_depth
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_esr_depth.cpp
        ${CORE_SOURCES}
    )
    target_compile_options(test_esr_depth PRIVATE -Wall -Wextra -O2)
    target_link_libraries(test_esr_depth PRIVATE m)
    add_test(NAME test_esr_depth COMMAND test_esr_depth)

    add_executable(test_esr_culling
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_esr_culling.cpp
        ${CORE_SOURCES}
    )
    target_compile_options(test_esr_culling PRIVATE -Wall -Wextra -O2)
    target_link_libraries(test_esr_culling PRIVATE m)
    add_test(NAME test_esr_culling COMMAND test_esr_culling)

    add_executable(test_esr_shader
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_esr_shader.cpp
        ${CORE_SOURCES}
    )
    target_compile_options(test_esr_shader PRIVATE -Wall -Wextra -O2)
    target_link_libraries(test_esr_shader PRIVATE m)
    add_test(NAME test_esr_shader COMMAND test_esr_shader)

    add_executable(test_esr_profiler
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_esr_profiler.cpp
        ${CORE_SOURCES}
    )
    target_compile_options(test_esr_profiler PRIVATE -Wall -Wextra -O2)
    target_link_libraries(test_esr_profiler PRIVATE m)
    add_test(NAME test_esr_profiler COMMAND test_esr_profiler)

    add_executable(test_esr_interp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_esr_interp.cpp
        ${CORE_SOURCES}
    )
    target_compile_options(test_esr_interp PRIVATE -Wall -Wextra -O2)
    target_link_libraries(test_esr_interp PRIVATE m)
    add_test(NAME test_esr_interp COMMAND test_esr_interp)

    add_executable(test_esr_lighting
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_esr_lighting.cpp
        ${CORE_SOURCES}
    )
    target_compile_options(test_esr_lighting PRIVATE -Wall -Wextra -O2)
    target_link_libraries(test_esr_lighting PRIVATE m)
    add_test(NAME test_esr_lighting COMMAND test_esr_lighting)

    # -------------------------------------------------------------
    # Public C API (REQ-8): static library + pure C consumers
    # -------------------------------------------------------------
    # libesr.a is what other (C or C++) teams link against; the only header
    # they need is include/esr/esr.h. Built without exceptions / RTTI so the
    # objects carry no C++ runtime dependency.
    add_library(esr STATIC ${CORE_SOURCES})
    target_include_directories(esr PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(esr PRIVATE -Wall -Wextra -O2 -fno-exceptions -fno-rtti)
    target_link_libraries(esr PUBLIC m)

    # Written in C99 and linked with the C linker (no libstdc++): building
    # this target proves esr.h is valid C and the library has a clean C ABI.
    add_executable(test_esr_api ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_esr_api.c)
    set_target_properties(test_esr_api PROPERTIES
        C_STANDARD 99 C_EXTENSIONS OFF LINKER_LANGUAGE C)
    target_compile_options(test_esr_api PRIVATE -Wall -Wextra -Wpedantic -Werror -O2)
    target_link_libraries(test_esr_api PRIVATE esr)
    add_test(NAME test_esr_api COMMAND test_esr_api)

    # CMake silently appends -lstdc++ when linking a C++ static library, so
    # also link by hand with the bare C compiler and no C++ runtime at all.
    add_test(NAME test_esr_api_pure_c_link
        COMMAND ${CMAKE_C_COMPILER} -std=c99 -Wl,--no-as-needed
                -I${CMAKE_CURRENT_SOURCE_DIR}/include
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_esr_api.c
                $<TARGET_FILE:esr> -lm
                -o ${CMAKE_CURRENT_BINARY_DIR}/test_esr_api_pure_c)

    add_executable(esr_c_api_example ${CMAKE_CURRENT_SOURCE_DIR}/examples/04_c_api/main.c)
    set_target_properties(esr_c_api_example PROPERTIES
        C_STANDARD 99 C_EXTENSIONS OFF LINKER_LANGUAGE C)
    target_compile_options(esr_c_api_example PRIVATE -Wall -Wextra -Wpedantic -Werror -O2)
    target_link_libraries(esr_c_api_example PRIVATE esr)

    # -------------------------------------------------------------
    # ESR Arcade: mini-games built only on the public C API (esr.h)
    # -------------------------------------------------------------
    file(GLOB GAME_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/games/*.cpp)
    add_library(esr_games_lib STATIC ${GAME_SOURCES})
    target_include_directories(esr_games_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/games)
    target_compile_options(esr_games_lib PRIVATE -Wall -Wextra -O2)
    target_link_libraries(esr_games_lib PUBLIC esr)

    # Plays every game with scripted input, saves screenshots, checks for errors.
    add_executable(esr_games_headless ${CMAKE_CURRENT_SOURCE_DIR}/platform/desktop/games_headless.cpp)
    target_compile_options(esr_games_headless PRIVATE -Wall -Wextra -O2)
    find_package(Threads REQUIRED)
    target_include_directories(esr_games_headless PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/platform/desktop)
    target_link_libraries(esr_games_headless PRIVATE esr_games_lib Threads::Threads)
    # Gameplay assertions + random-input invariant run (20 s per game in CI).
    add_executable(test_games ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_games.cpp)
    target_compile_options(test_games PRIVATE -Wall -Wextra -O2)
    target_include_directories(test_games PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/platform/desktop)
    target_link_libraries(test_games PRIVATE esr_games_lib Threads::Threads)
    add_test(NAME test_games COMMAND test_games 20)

    add_test(NAME test_games_smoke
             COMMAND esr_games_headless ${CMAKE_CURRENT_BINARY_DIR}/games_smoke 12
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    add_test(NAME test_games_smoke_2cores
             COMMAND esr_games_headless ${CMAKE_CURRENT_BINARY_DIR}/games_smoke_2cores 12 2
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

    # -------------------------------------------------------------
    # Benchmarks (not part of ctest: timings are machine dependent)
    # -------------------------------------------------------------
    add_executable(bench_esr_raster
        ${CMAKE_CURRENT_SOURCE_DIR}/examples/03_pipeline_benchmark/bench_raster.cpp
        ${CORE_SOURCES}
    )
    target_compile_options(bench_esr_raster PRIVATE -Wall -Wextra -O2)
    target_link_libraries(bench_esr_raster PRIVATE m)

    # -------------------------------------------------------------
    # Interactive Desktop 3D Live Viewer with Real-Time HUD
    # -------------------------------------------------------------
    find_package(SDL2 QUIET)
    if(SDL2_FOUND)
        message(STATUS "Found SDL2 - Building interactive viewer target 'esr_viewer'...")
        add_executable(esr_viewer
            ${CMAKE_CURRENT_SOURCE_DIR}/platform/desktop/viewer.cpp
            ${CORE_SOURCES}
        )
        target_include_directories(esr_viewer PRIVATE ${SDL2_INCLUDE_DIRS})
        target_compile_options(esr_viewer PRIVATE -Wall -Wextra -O2)
        target_link_libraries(esr_viewer PRIVATE ${SDL2_LIBRARIES} m)

        # Playable ESR Arcade window (keyboard or a gamepad with two sticks).
        add_executable(esr_games ${CMAKE_CURRENT_SOURCE_DIR}/platform/desktop/games_sdl.cpp)
        target_include_directories(esr_games PRIVATE ${SDL2_INCLUDE_DIRS}
                                   ${CMAKE_CURRENT_SOURCE_DIR}/platform/desktop)
        target_compile_options(esr_games PRIVATE -Wall -Wextra -O2)
        target_link_libraries(esr_games PRIVATE esr_games_lib ${SDL2_LIBRARIES} Threads::Threads)
    endif()

else()
    include($ENV{IDF_PATH}/tools/cmake/project.cmake)
    project(ESR)
endif()
