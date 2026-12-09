if(ESR_JOYSTICK_TEST)
    set(app_entry ${CMAKE_SOURCE_DIR}/main/joystick_test.cpp)
else()
    set(app_entry ${CMAKE_SOURCE_DIR}/main/main.cpp)
endif()

FILE(GLOB_RECURSE platform_and_core_sources
    ${CMAKE_SOURCE_DIR}/platform/esp32/*.*
    ${CMAKE_SOURCE_DIR}/src/core/*.cpp
)

idf_component_register(
    SRCS ${app_entry} ${platform_and_core_sources}
    INCLUDE_DIRS "." "${CMAKE_SOURCE_DIR}/include" "${CMAKE_SOURCE_DIR}/platform/esp32"
    REQUIRES driver esp_hw_support esp_timer esp_adc
)
