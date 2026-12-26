#pragma once

// =============================================================================
// node_viewer.hpp - shared StateScript graph view for the overlay DLL and
// standalone UI test executable.
//
// The view is renderer-agnostic: it only needs an active ImGui context and is
// used by both UI/ui.cpp and tests/node_viewer_test.cpp.
//
// The node widgets themselves are the blueprint utilities copied from
// imgui-node-editor/examples/blueprints-example into UI/utilities/.
// =============================================================================

namespace node_viewer
{
// Creates the node editor and populates it with the demo graph. Call once,
// after ImGui::CreateContext() and before the first frame.
void Init();

// Destroys the editor and the demo graph. Call before ImGui::DestroyContext().
void Shutdown();

// Draws the toolbar and the node editor inside the current ImGui window.
// Call between ImGui::NewFrame() and ImGui::Render().
void Draw();
}    // namespace node_viewer
