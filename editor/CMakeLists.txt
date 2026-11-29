# editor/CMakeLists.txt
#
# Dear ImGui editor tooling subsystem, guarded by EDITOR flag.

if(NOT ANTERAY_BUILD_EDITOR)
    return()
endif()

find_package(SDL3 CONFIG REQUIRED)

include(FetchContent)

FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.91.8-docking
    GIT_SHALLOW    TRUE
)
FetchContent_GetProperties(imgui)
if(NOT imgui_POPULATED)
    FetchContent_Populate(imgui)
    add_library(imgui_static STATIC
        ${imgui_SOURCE_DIR}/imgui.cpp
        ${imgui_SOURCE_DIR}/imgui_draw.cpp
        ${imgui_SOURCE_DIR}/imgui_tables.cpp
        ${imgui_SOURCE_DIR}/imgui_widgets.cpp
        ${imgui_SOURCE_DIR}/imgui_demo.cpp
    )
    set_target_properties(imgui_static PROPERTIES SYSTEM TRUE)
    target_include_directories(imgui_static
        SYSTEM PUBLIC
            ${imgui_SOURCE_DIR}
    )
    if(MSVC)
        target_compile_options(imgui_static PRIVATE /w)
    else()
        target_compile_options(imgui_static PRIVATE -w)
    endif()
    target_compile_definitions(imgui_static PUBLIC ImDrawIdx=unsigned\ int)
endif()

add_library(editor_lib STATIC
    src/content_browser_controller.cpp
    src/editor_camera.cpp
    src/editor_engine.cpp
    src/imgui_rhi_backend.cpp
    src/editor_preferences.cpp
    src/editor_preferences_serializer.cpp
    src/editor_theme.cpp
    src/external_editor.cpp
    src/external_editor_service.cpp
    src/selection_model.cpp
    src/ui_helpers.cpp
    src/workspace_manager.cpp
    src/panels/hierarchy_panel.cpp
    src/panels/inspector_panel.cpp
    src/panels/viewport_panel.cpp
    src/panels/console_panel.cpp
    src/panels/metrics_panel.cpp
    src/panels/conductor_panel.cpp
    src/panels/content_browser_panel.cpp
    src/panels/settings_panel.cpp
)
add_library(anteray::editor_lib ALIAS editor_lib)

target_include_directories(editor_lib
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
    SYSTEM PRIVATE
        ${imgui_SOURCE_DIR}
        ${imgui_SOURCE_DIR}/backends
)

target_link_libraries(editor_lib
    PUBLIC
        anteray::engine_flags
        anteray::engine_core
        anteray::engine_platform
        anteray::engine_rhi
        anteray::engine_world
        anteray::engine_framework
        anteray::engine_physics
        anteray::engine_render
        anteray::engine_anim
        anteray::engine_script
    PRIVATE
        imgui_static
        SDL3::SDL3
)
