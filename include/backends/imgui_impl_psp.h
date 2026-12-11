// dear imgui: Platform Backend for PSP
// This implements both the platform and the renderer PSP GU

// Implemented features:
//  [X] Platform: Mouse support from the pad.
//  [X] Platform: Gamepad support. Enabled with 'io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad'.
//  [X] Renderer: Uploaded and caller owned GU textures.

#pragma once
#include <pspgu.h>
#include "imgui.h"

IMGUI_IMPL_API bool ImGui_ImplPSP_Init();
// Finish and submit any GU lists using the font texture before shutdown. Call before sceGuTerm().
IMGUI_IMPL_API void ImGui_ImplPSP_Shutdown();
IMGUI_IMPL_API void ImGui_ImplPSP_NewFrame();
IMGUI_IMPL_API void ImGui_ImplPSP_RenderDrawData(ImDrawData* draw_data);

// Copies pixels in the specified GU format into a static texture for ImGui::Image().
// Supported formats are GU_PSM_5650, GU_PSM_5551, GU_PSM_4444 and GU_PSM_8888.
// Linear input is tightly packed. For swizzled input, round width and height up to powers of two.
// The GU layout uses that row pitch and storage height with minimums of 16 bytes and 8 rows.
// Width and height must each be in [1, 512]. Returns ImTextureID_Invalid on failure.
IMGUI_IMPL_API ImTextureID ImGui_ImplPSP_CreateTexture(const void* pixels, int width, int height,
    int pixel_format = GU_PSM_8888, bool swizzled = false);

// Wraps existing 16 byte aligned GU texture memory for ImGui::Image().
// Supports GU_PSM_5650, GU_PSM_5551, GU_PSM_4444 and GU_PSM_8888 including swizzled data.
// Width and height describe the logical image. GU dimensions are powers of two up to 512.
// Stride is in pixels, covers the GU width and gives a multiple of 16 bytes per row.
// The caller supplies padded storage, handles cache writeback after CPU writes and keeps
// the backing memory alive until the texture ID is destroyed. Returns ImTextureID_Invalid on failure.
IMGUI_IMPL_API ImTextureID ImGui_ImplPSP_WrapTexture(const void* pixels, int width, int height,
    int gu_width, int gu_height, int stride, int pixel_format = GU_PSM_8888, bool swizzled = false);

// Finish and submit all GU lists referencing this texture before calling. This waits for the GU.
// Call before sceGuTerm() and stop using the handle in subsequent ImGui draws.
// Frees the pixel buffer for created textures. The caller retains ownership for wrapped textures.
IMGUI_IMPL_API void ImGui_ImplPSP_DestroyTexture(ImTextureID texture_id);

// Registers a firmware Latin face (ltn0.pgf through ltn15.pgf) at its native bitmap size.
// Call after ImGui::CreateContext() and before ImGui_ImplPSP_Init().
// A null range uses ImGui's default Latin range. Keep custom ranges alive while the atlas uses them.
// Returns nullptr when the requested firmware font cannot be loaded.
IMGUI_IMPL_API ImFont* ImGui_ImplPSP_AddSystemFont(int font_index = 0, const ImWchar* glyph_ranges = nullptr);
