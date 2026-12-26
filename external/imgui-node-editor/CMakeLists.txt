

add_library(IMGUI_NODE_EDITOR STATIC
        crude_json.cpp
        crude_json.h
        imgui_bezier_math.h
        imgui_canvas.cpp
        imgui_canvas.h
        imgui_extra_math.h
        imgui_node_editor.cpp
        imgui_node_editor.h
        imgui_node_editor_api.cpp
        imgui_node_editor_internal.h
)

target_include_directories(IMGUI_NODE_EDITOR PUBLIC
        ${CMAKE_SOURCE_DIR}/external/imgui_Stack_Layout
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_features(IMGUI_NODE_EDITOR PUBLIC cxx_std_20)