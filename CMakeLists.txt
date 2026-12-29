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
option(IMGUI_OVERLAY_BUILD_UI_TEST "Build the standalone remote debugger window (Win32 + D3D11)" ON)
option(IMGUI_OVERLAY_BUILD_DEBUGGER_PROTOCOL_TEST "Build the headless remote debugger protocol smoke test" ON)

# The package selects matching Debug/Release libraries and brings in Abseil
# and utf8_range. Use C++20 and the default MSVC /MD[d] for all three.
list(PREPEND CMAKE_PREFIX_PATH "${CMAKE_CURRENT_SOURCE_DIR}/.deps/protobuf-install")
set(CMAKE_MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release)
set(CMAKE_MAP_IMPORTED_CONFIG_MINSIZEREL Release)
find_package(Protobuf CONFIG REQUIRED)

set(DEBUGGER_PROTO_SOURCES
        generated/remote_debugger.pb.h
        generated/remote_debugger.pb.cc
)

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
set(ZLIB_STATIC "${ZLIB_ROOT}/lib/libzs.lib")
set(ZLIB_DEBUG "${CMAKE_CURRENT_SOURCE_DIR}/.deps/zlib-debug/libzsd.lib")
if(EXISTS "${ZLIB_DEBUG}")
    set(ZLIB_STATIC debug "${ZLIB_DEBUG}" optimized "${ZLIB_STATIC}")
endif()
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
        UI/debug_client.hpp
        UI/debug_client.cpp
        UI/debug_snapshot.hpp
        ${DEBUGGER_PROTO_SOURCES}
        UI/d3d11hooks.cpp
        UI/node_viewer.hpp
        UI/node_viewer.cpp
        UI/statescript_annotations.hpp
        UI/statescript_annotations.cpp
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
        ${CMAKE_CURRENT_SOURCE_DIR}/generated
)

target_link_libraries(d3d11_imgui_hook PRIVATE
        d3d11
        dxgi
        hooks
        IMGUI_NODE_EDITOR
        ${ZLIB_STATIC}
        ws2_32
        protobuf::libprotobuf-lite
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
                UI/statescript_annotations.hpp
                UI/statescript_annotations.cpp
                UI/statescript_graph.hpp
                UI/statescript_graph.cpp
                UI/graph_view_model.hpp
                UI/graph_view_model.cpp
                UI/debug_session.hpp
                UI/debug_snapshot.hpp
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
                ${ZLIB_STATIC}
        )

        add_custom_command(TARGET node_viewer_test POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/injector.ini"
                "$<TARGET_FILE_DIR:node_viewer_test>/injector.ini"
        )
    endif()
endif()

# -----------------------------------------------------------------------------
# Standalone remote debugger window. This reuses the exact overlay_ui drawing
# code from the injected DLL, with a local D3D11 host instead of a game hook.
# The executable is a first-class debugger target so it can be launched and
# debugged directly from CLion or Visual Studio.
# -----------------------------------------------------------------------------
if(IMGUI_OVERLAY_BUILD_UI_TEST)
    if(NOT WIN32)
        message(STATUS "IMGUI_OVERLAY_BUILD_UI_TEST requires Win32; skipping debugger_ui_test")
    else()
        add_executable(debugger_ui_test WIN32
                tests/ui_test.cpp
                UI/ui.cpp
                UI/ui.h
                UI/debug_client.hpp
                UI/debug_client.cpp
                UI/debug_snapshot.hpp
                ${DEBUGGER_PROTO_SOURCES}
                UI/node_viewer.cpp
                UI/node_viewer.hpp
                UI/statescript_annotations.hpp
                UI/statescript_annotations.cpp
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
        target_include_directories(debugger_ui_test PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}
                ${IMGUI_DIR}
                ${IMGUI_DIR}/backends
                ${CMAKE_SOURCE_DIR}/external/json
                ${IMGUI_NODE_EDITOR_DIR}
                ${ZLIB_ROOT}/include
                ${CMAKE_CURRENT_SOURCE_DIR}/generated
        )
        target_link_libraries(debugger_ui_test PRIVATE
                d3d11
                dxgi
                ws2_32
                IMGUI_NODE_EDITOR
                ${ZLIB_STATIC}
                protobuf::libprotobuf-lite
        )

        # Keep the old target name usable in existing local build commands while
        # exposing the descriptive debugger_ui_test target in IDEs.
        add_custom_target(ui_test DEPENDS debugger_ui_test)

        # Node Viewer resolves its graph bundle relative to injector.ini. The
        # standalone debugger has no injected DLL directory, so stage the same
        # configuration beside the executable.
        add_custom_command(TARGET debugger_ui_test POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/injector.ini"
                "$<TARGET_FILE_DIR:debugger_ui_test>/injector.ini"
        )
    endif()
endif()

if(IMGUI_OVERLAY_BUILD_DEBUGGER_PROTOCOL_TEST AND WIN32)
    add_executable(debugger_client_protocol_test
            tests/debugger_client_protocol_test.cpp
            UI/debug_client.hpp
            UI/debug_client.cpp
            ${DEBUGGER_PROTO_SOURCES}
    )
    target_include_directories(debugger_client_protocol_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/generated
    )
    target_link_libraries(debugger_client_protocol_test PRIVATE
            ws2_32
            protobuf::libprotobuf-lite
    )
endif()

if(IMGUI_OVERLAY_DEPLOY_HOOK)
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
endif()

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
