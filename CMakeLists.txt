cmake_minimum_required(VERSION 3.20)

project(imgui_overlay CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if (MSVC OR "${CMAKE_CXX_SIMULATE_ID}" STREQUAL "MSVC")
    add_compile_options(/utf-8)
endif()
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

option(IMGUI_OVERLAY_BUILD_TESTS "Build the hooking library tests" ON)
option(IMGUI_OVERLAY_BUILD_NODE_VIEWER_TEST "Build the standalone node viewer test window (Win32 + D3D11)" ON)

# -----------------------------------------------------------------------------
# Standalone hook management library (no dependency on common/ or strings/)
# -----------------------------------------------------------------------------
add_library(hooks STATIC
        hooks/hooks.cpp
        hooks/win32_hook.cpp
        hooks/hooks.h
        hooks/hooks_internal.h
        hooks/hooks_win32.h
)
target_include_directories(hooks PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(hooks PUBLIC cxx_std_20)

if(WIN32 AND (MSVC OR "${CMAKE_CXX_SIMULATE_ID}" STREQUAL "MSVC"))
    target_compile_options(hooks PRIVATE /W4)
endif()

# -----------------------------------------------------------------------------
# The injector host. It only loads the DLL; the hooking layer and the overlay
# must live in the injected DLL. (If the hooking layer were linked into this
# EXE, the EXE's own LoadLibrary*/GetProcAddress imports would not be patched,
# because the hook manager never patches its own module.)
# -----------------------------------------------------------------------------
add_executable(injector
        main.cpp
        injector/config.cpp
        injector/config.h
        injector/ini_file.cpp
        injector/ini_file.h
        injector/injector.cpp
)
target_include_directories(injector PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(injector PRIVATE hooks)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/injector.ini")
    add_custom_command(TARGET injector POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/injector.ini"
                "$<TARGET_FILE_DIR:injector>/injector.ini"
    )
endif()

# -----------------------------------------------------------------------------
# The injected D3D11 + ImGui overlay DLL.
# -----------------------------------------------------------------------------
add_subdirectory(external/imgui-node-editor)

set(ZLIB_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/external/zlib)
set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui_Stack_Layout)
set(IMGUI_NODE_EDITOR_DIR ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui-node-editor)
set(IMGUI_SOURCES
        ${IMGUI_DIR}/imgui.cpp
        ${IMGUI_DIR}/imgui_draw.cpp
        ${IMGUI_DIR}/imgui_tables.cpp
        ${IMGUI_DIR}/imgui_widgets.cpp
        ${IMGUI_DIR}/imgui_demo.cpp
        ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
        ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
        ${IMGUI_DIR}/imgui_stacklayout.cpp
)

add_library(d3d11_imgui_hook SHARED
        UI/ui.cpp
        UI/ui.h
        UI/d3d11hooks.cpp
        UI/node_viewer.hpp
        UI/node_viewer.cpp
        UI/statescript_graph.hpp
        UI/statescript_graph.cpp
        UI/graph_view_model.hpp
        UI/graph_view_model.cpp
        UI/debug_session.hpp
        UI/statescript_view.hpp
        UI/statescript_view.cpp
        UI/statescript_graph_builder.cpp
        UI/statescript_layout.hpp
        UI/statescript_layout.cpp
        injector/ini_file.cpp
        injector/ini_file.h
        ${IMGUI_SOURCES}
        UI/utils.cpp

        UI/utilities/builders.cpp
        UI/utilities/drawing.cpp
        UI/utilities/widgets.cpp
        stu/def.h
        stu/def.cpp
        stu/expr.h
        stu/expr.cpp
        UI/utils.h
)

target_include_directories(d3d11_imgui_hook PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${IMGUI_DIR}
        ${IMGUI_DIR}/backends
        ${CMAKE_SOURCE_DIR}/external/json
        ${CMAKE_SOURCE_DIR}/external/imgui-node-editor
        ${ZLIB_ROOT}/include
)

target_link_libraries(d3d11_imgui_hook PRIVATE
        d3d11
        dxgi
        hooks
        IMGUI_NODE_EDITOR
        ${ZLIB_ROOT}/lib/libzs.lib
)

# -----------------------------------------------------------------------------
# Standalone test window for the node editor demo in UI/node_viewer.cpp.
# It links the same ImGui / imgui-node-editor / UI utilities sources as the
# DLL, but owns a Win32 + D3D11 window instead of hooking a game, so the node
# UI can be debugged directly. Toggle with
#   -DIMGUI_OVERLAY_BUILD_NODE_VIEWER_TEST=OFF
# -----------------------------------------------------------------------------
if(IMGUI_OVERLAY_BUILD_NODE_VIEWER_TEST)
    if(NOT WIN32)
        message(STATUS "IMGUI_OVERLAY_BUILD_NODE_VIEWER_TEST requires Win32; skipping node_viewer_test")
    else()
        add_executable(node_viewer_test WIN32
                tests/node_viewer_test.cpp
                UI/node_viewer.cpp
                UI/node_viewer.hpp
                UI/statescript_graph.hpp
                UI/statescript_graph.cpp
                UI/graph_view_model.hpp
                UI/graph_view_model.cpp
                UI/debug_session.hpp
                UI/statescript_view.hpp
                UI/statescript_view.cpp
                UI/statescript_graph_builder.cpp
        UI/statescript_layout.hpp
        UI/statescript_layout.cpp
        injector/ini_file.cpp
        injector/ini_file.h
                stu/def.h
                stu/def.cpp
                stu/expr.h
                stu/expr.cpp
                ${IMGUI_SOURCES}
                UI/utilities/builders.cpp
                UI/utilities/drawing.cpp
                UI/utilities/widgets.cpp
        )

        target_include_directories(node_viewer_test PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}
                ${IMGUI_DIR}
                ${IMGUI_DIR}/backends
                ${CMAKE_SOURCE_DIR}/external/json
                ${IMGUI_NODE_EDITOR_DIR}
                ${ZLIB_ROOT}/include
        )

        target_link_libraries(node_viewer_test PRIVATE
                d3d11
                dxgi
                IMGUI_NODE_EDITOR
                ${ZLIB_ROOT}/lib/libzs.lib
        )

        add_custom_command(TARGET node_viewer_test POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/injector.ini"
                "$<TARGET_FILE_DIR:node_viewer_test>/injector.ini"
        )
    endif()
endif()

add_custom_command(TARGET d3d11_imgui_hook POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
        "D:/CODE/imgui"

        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:d3d11_imgui_hook>"
        "D:/CODE/imgui"

        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/injector.ini"
        "D:/CODE/imgui/injector.ini"
)

add_custom_command(TARGET d3d11_imgui_hook POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/injector.ini"
        "$<TARGET_FILE_DIR:d3d11_imgui_hook>/injector.ini"
)

if(IMGUI_OVERLAY_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    enable_testing()
    add_subdirectory(tests)
elseif(IMGUI_OVERLAY_BUILD_TESTS)
    message(STATUS "IMGUI_OVERLAY_BUILD_TESTS is ON but tests/CMakeLists.txt is missing; skipping tests")
endif()
