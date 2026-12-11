set(extra_sources "")
set(extra_includes "")

if(ESR_JOYSTICK_TEST)
    set(app_entry ${CMAKE_SOURCE_DIR}/main/joystick_test.cpp)
elseif(ESR_GAMES)
    # ESR Arcade: mini-games built on esr.h (pio run -e games)
    set(app_entry ${CMAKE_SOURCE_DIR}/main/games_main.cpp)
    file(GLOB extra_sources ${CMAKE_SOURCE_DIR}/games/*.cpp)
    set(extra_includes "${CMAKE_SOURCE_DIR}/games")
else()
    set(app_entry ${CMAKE_SOURCE_DIR}/main/main.cpp)
endif()

FILE(GLOB_RECURSE platform_and_core_sources
    ${CMAKE_SOURCE_DIR}/platform/esp32/*.*
    ${CMAKE_SOURCE_DIR}/src/core/*.cpp
)

idf_component_register(
    SRCS ${app_entry} ${platform_and_core_sources} ${extra_sources}
    INCLUDE_DIRS "." "${CMAKE_SOURCE_DIR}/include" "${CMAKE_SOURCE_DIR}/platform/esp32" ${extra_includes}
    REQUIRES driver esp_hw_support esp_timer esp_adc
)

if(ESR_GAMES)
    # Game logic + rasterizer are hot loops: build them for speed.
    target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
    if(ESR_GAMES_BENCH)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE GAMES_BENCHMARK=1)
    endif()
endif()
