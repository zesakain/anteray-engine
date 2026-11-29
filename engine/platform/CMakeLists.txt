# engine/platform/CMakeLists.txt
#
# Platform module library managing SDL3 windowing and input abstractions.

find_package(SDL3 CONFIG REQUIRED)

set(ANTERAY_PLATFORM_SOURCES
    src/sdl_platform.cpp
    src/sdl_window.cpp
)

if(WIN32)
    list(APPEND ANTERAY_PLATFORM_SOURCES src/win32/win32_host_os.cpp)
else()
    list(APPEND ANTERAY_PLATFORM_SOURCES src/linux/linux_host_os.cpp)
endif()

add_library(engine_platform STATIC ${ANTERAY_PLATFORM_SOURCES})
add_library(anteray::engine_platform ALIAS engine_platform)

target_include_directories(engine_platform
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
)

target_link_libraries(engine_platform
    PUBLIC
        anteray::engine_flags
        anteray::engine_core
    PRIVATE
        SDL3::SDL3
)
