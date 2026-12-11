#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <new>

#include <intraFont.h>
#include <pspctrl.h>
#include <pspgu.h>
#include <psprtc.h>
#include <psputils.h>

#include "backends/imgui_impl_psp.h"
#include "imgui.h"
#include "imgui_internal.h"

// Uses intraFont (https://github.com/pspdev/libintraFont).
// Use its PGF decoder with a linear scratch cache. ImGui owns the rendered atlas.
extern "C" unsigned short intraFontGetID(intraFont* font, cccUCS2 codepoint);
extern "C" int intraFontGetBMP(intraFont* font, unsigned short id, unsigned char glyph_type);

namespace {

struct _psp_vertex {
    float u, v;
    unsigned int color;
    float x, y, z;
};

struct _psp_texture {
    const void* pixels;
    int width, height;
    int gu_width, gu_height;
    int stride; // In pixels
    int pixel_format;
    bool swizzled;
    bool owns_pixels;
};

struct _psp_system_font {
    intraFont* pgf;
    int ascent;
    int descent;
};

constexpr int _psp_screen_width = 480;
constexpr int _psp_screen_height = 272;
constexpr int _psp_pad_deadzone = 20;
constexpr float _psp_pad_speed = 5.0f;
constexpr int _psp_max_texture_size = 512;
constexpr int _psp_max_texture_stride = 1024;
constexpr int _psp_texture_alignment = 16;
constexpr int _psp_swizzle_block_height = 8;

static ImTextureID font_texture = ImTextureID_Invalid;
static ImVec2 mouse_position(240, 136); // Center

static int _next_pot(const int v)
{
    int result = 1;
    while (result < v) {
        result <<= 1;
    }
    return result;
}

static int _texture_bytes_per_pixel(int pixel_format)
{
    switch (pixel_format) {
    case GU_PSM_5650:
    case GU_PSM_5551:
    case GU_PSM_4444:
        return 2;
    case GU_PSM_8888:
        return 4;
    default:
        return 0;
    }
}

static bool _has_bitmap(const Glyph& glyph)
{
    const int layout = glyph.flags & PGF_BMP_OVERLAY;
    return glyph.width != 0 && glyph.height != 0 && (layout == PGF_BMP_H_ROWS || layout == PGF_BMP_V_ROWS);
}

static bool _init_font_source(ImFontAtlas*, ImFontConfig* source)
{
    const int font_index = *static_cast<const int*>(source->FontData);
    char path[32];
    std::snprintf(path, sizeof(path), "flash0:/font/ltn%d.pgf", font_index);
    if (!intraFontInit()) {
        return false;
    }
    intraFont* pgf = intraFontLoad(path, INTRAFONT_CACHE_MED);
    if (!pgf) {
        return false;
    }
    if (pgf->fileType != FILETYPE_PGF || intraFontGetID(pgf, '?') >= pgf->n_chars) {
        intraFontUnload(pgf);
        return false;
    }

    int ascent = 0;
    int descent = 0;
    for (int id = 0; id < pgf->n_chars; ++id) {
        const Glyph& glyph = pgf->glyph[id];
        if (_has_bitmap(glyph)) {
            ascent = ImMax(ascent, static_cast<int>(glyph.top));
            descent = ImMax(descent, glyph.height - glyph.top);
        }
    }
    const float native_size = ImMax(static_cast<float>(ascent + descent), std::round(pgf->advancey * 0.25f));
    if (native_size <= 0.0f) {
        intraFontUnload(pgf);
        return false;
    }

    _psp_system_font* font = new (std::nothrow) _psp_system_font { pgf, ascent, descent };
    if (!font) {
        intraFontUnload(pgf);
        return false;
    }

    source->FontLoaderData = font;
    source->SizePixels = native_size;
    source->DstFont->LegacySize = source->SizePixels;
    return true;
}

static void _destroy_font_source(ImFontAtlas*, ImFontConfig* source)
{
    _psp_system_font* font = static_cast<_psp_system_font*>(source->FontLoaderData);
    if (font) {
        intraFontUnload(font->pgf);
        delete font;
        source->FontLoaderData = nullptr;
    }
}

static unsigned short _glyph_index(intraFont* pgf, unsigned int codepoint)
{
    return codepoint <= 0xffff ? intraFontGetID(pgf, static_cast<cccUCS2>(codepoint)) : 0xffff;
}

static bool _font_has_glyph(ImFontAtlas*, ImFontConfig* source, ImWchar codepoint)
{
    const _psp_system_font* font = static_cast<const _psp_system_font*>(source->FontLoaderData);
    return _glyph_index(font->pgf, codepoint) < font->pgf->n_chars;
}

static bool _init_baked_font(ImFontAtlas*, ImFontConfig* source, ImFontBaked* baked, void*)
{
    const _psp_system_font* font = static_cast<const _psp_system_font*>(source->FontLoaderData);
    const float scale = baked->Size / source->SizePixels;
    baked->Ascent = std::round(font->ascent * scale);
    baked->Descent = -std::round(font->descent * scale);
    return true;
}

static int _glyph_parts(intraFont* pgf, unsigned short id, unsigned short (&parts)[3])
{
    const Glyph& glyph = pgf->glyph[id];
    if (_has_bitmap(glyph)) {
        parts[0] = id;
        return 1;
    }
    if ((glyph.flags & PGF_BMP_OVERLAY) != PGF_BMP_OVERLAY) {
        return 0;
    }

    // Composite PGF glyphs refer to up to three bitmaps sharing the same baseline.
    const unsigned char* components = pgf->fontdata + glyph.ptr;
    int count = 0;
    for (int part = 0; part < 3; ++part) {
        const unsigned int codepoint = components[part * 2] | (components[part * 2 + 1] << 8);
        const unsigned short component = _glyph_index(pgf, codepoint);
        if (codepoint != 0 && component < pgf->n_chars && _has_bitmap(pgf->glyph[component])) {
            parts[count++] = component;
        }
    }
    return count;
}

static bool _load_baked_glyph(ImFontAtlas* atlas, ImFontConfig* source, ImFontBaked* baked, void*,
    ImWchar codepoint, ImFontGlyph* out_glyph, float* out_advance)
{
    const _psp_system_font* font = static_cast<const _psp_system_font*>(source->FontLoaderData);
    intraFont* pgf = font->pgf;
    const unsigned short id = _glyph_index(pgf, codepoint);
    if (id >= pgf->n_chars) {
        return false;
    }

    const float scale = baked->Size / source->SizePixels;
    const float advance = pgf->glyph[id].advance * 0.25f * scale;
    if (out_advance) {
        *out_advance = advance;
        return true;
    }
    out_glyph->Codepoint = codepoint;
    out_glyph->AdvanceX = advance;

    unsigned short parts[3];
    const int part_count = _glyph_parts(pgf, id, parts);
    if (part_count == 0) {
        return true; // Space and other glyphs with advance only.
    }

    const Glyph& first = pgf->glyph[parts[0]];
    int left = first.left;
    int top = -first.top;
    int right = left + first.width;
    int bottom = top + first.height;
    for (int part = 1; part < part_count; ++part) {
        const Glyph& glyph = pgf->glyph[parts[part]];
        left = ImMin(left, static_cast<int>(glyph.left));
        top = ImMin(top, -glyph.top);
        right = ImMax(right, glyph.left + glyph.width);
        bottom = ImMax(bottom, glyph.height - glyph.top);
    }
    const int width = right - left;
    const int height = bottom - top;
    ImVector<unsigned char>& bitmap = atlas->Builder->TempBuffer;
    bitmap.resize(width * height);
    std::memset(bitmap.Data, 0, bitmap.Size);

    for (int part = 0; part < part_count; ++part) {
        if (!intraFontGetBMP(pgf, parts[part], PGF_CHARGLYPH)) {
            return false;
        }
        const Glyph& glyph = pgf->glyph[parts[part]];
        const int offset = (-glyph.top - top) * width + glyph.left - left;
        for (int y = 0; y < glyph.height; ++y) {
            const int row = (glyph.y + y) * pgf->texWidth + glyph.x;
            for (int x = 0; x < glyph.width; ++x) {
                const int texel = row + x;
                const int coverage = (pgf->texture[texel / 2] >> ((texel & 1) * 4)) & 15;
                unsigned char& alpha = bitmap[offset + y * width + x];
                alpha = static_cast<unsigned char>(ImMax(static_cast<int>(alpha), coverage * 17));
            }
        }
    }

    const ImFontAtlasRectId rect_id = ImFontAtlasPackAddRect(atlas, width, height);
    if (rect_id == ImFontAtlasRectId_Invalid) {
        return false;
    }
    out_glyph->X0 = left * scale;
    out_glyph->X1 = right * scale;
    out_glyph->Y0 = baked->Ascent + top * scale;
    out_glyph->Y1 = baked->Ascent + bottom * scale;
    out_glyph->Visible = true;
    out_glyph->PackId = rect_id;
    ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, source, out_glyph,
        ImFontAtlasPackGetRect(atlas, rect_id), bitmap.Data, ImTextureFormat_Alpha8, width);
    return true;
}

static const ImFontLoader psp_font_loader = [] {
    ImFontLoader loader;
    loader.Name = "PSP PGF";
    loader.FontSrcInit = _init_font_source;
    loader.FontSrcDestroy = _destroy_font_source;
    loader.FontSrcContainsGlyph = _font_has_glyph;
    loader.FontBakedInit = _init_baked_font;
    loader.FontBakedLoadGlyph = _load_baked_glyph;
    return loader;
}();

}

IMGUI_IMPL_API ImTextureID ImGui_ImplPSP_CreateTexture(const void* pixels, int width, int height, int pixel_format, bool swizzled)
{
    const int bytes_per_pixel = _texture_bytes_per_pixel(pixel_format);
    if (bytes_per_pixel == 0 || !pixels || width < 1 || height < 1
        || width > _psp_max_texture_size || height > _psp_max_texture_size) {
        return ImTextureID_Invalid;
    }

    const int gu_width = _next_pot(width);
    const int gu_height = _next_pot(height);
    const int min_stride = _psp_texture_alignment / bytes_per_pixel;
    const int stride = gu_width < min_stride ? min_stride : gu_width;
    const int stride_bytes = stride * bytes_per_pixel;
    const int storage_height = swizzled && gu_height < _psp_swizzle_block_height ? _psp_swizzle_block_height : gu_height;
    const int texture_size = stride_bytes * storage_height;

    unsigned char* storage = static_cast<unsigned char*>(memalign(_psp_texture_alignment, texture_size));
    if (!storage) {
        return ImTextureID_Invalid;
    }

    const ImTextureID texture_id = ImGui_ImplPSP_WrapTexture(storage, width, height, gu_width, gu_height, stride, pixel_format, swizzled);
    if (texture_id == ImTextureID_Invalid) {
        std::free(storage);
        return ImTextureID_Invalid;
    }

    reinterpret_cast<_psp_texture*>(texture_id)->owns_pixels = true;

    if (swizzled) {
        std::memcpy(storage, pixels, texture_size);
    } else {
        std::memset(storage, 0, texture_size);
        const unsigned char* source = static_cast<const unsigned char*>(pixels);
        const int row_bytes = width * bytes_per_pixel;
        for (int y = 0; y < height; ++y) {
            unsigned char* row = storage + y * stride_bytes;
            std::memcpy(row, source + y * row_bytes, row_bytes);
            // Extend the edge by one texel
            if (width < gu_width) {
                std::memcpy(row + row_bytes, row + row_bytes - bytes_per_pixel, bytes_per_pixel);
            }
        }
        if (height < gu_height) {
            std::memcpy(storage + height * stride_bytes, storage + (height - 1) * stride_bytes, stride_bytes);
        }
    }

    sceKernelDcacheWritebackRange(storage, texture_size);
    return texture_id;
}

IMGUI_IMPL_API ImTextureID ImGui_ImplPSP_WrapTexture(const void* pixels, int width, int height,
    int gu_width, int gu_height, int stride, int pixel_format, bool swizzled)
{
    if (!pixels || reinterpret_cast<std::uintptr_t>(pixels) % _psp_texture_alignment != 0
        || width < 1 || height < 1 || gu_width < width || gu_height < height
        || gu_width > _psp_max_texture_size || gu_height > _psp_max_texture_size
        || (gu_width & (gu_width - 1)) != 0 || (gu_height & (gu_height - 1)) != 0
        || stride < gu_width || stride > _psp_max_texture_stride) {
        return ImTextureID_Invalid;
    }

    const int bytes_per_pixel = _texture_bytes_per_pixel(pixel_format);
    if (bytes_per_pixel == 0 || stride * bytes_per_pixel % _psp_texture_alignment != 0) {
        return ImTextureID_Invalid;
    }

    _psp_texture* texture = new (std::nothrow) _psp_texture { pixels, width, height, gu_width, gu_height, stride, pixel_format, swizzled, false };
    return texture ? reinterpret_cast<ImTextureID>(texture) : ImTextureID_Invalid;
}

IMGUI_IMPL_API void ImGui_ImplPSP_DestroyTexture(ImTextureID texture_id)
{
    if (texture_id == ImTextureID_Invalid) {
        return;
    }

    _psp_texture* texture = reinterpret_cast<_psp_texture*>(texture_id);
    sceGuSync(GU_SYNC_FINISH, GU_SYNC_WAIT);
    if (texture->owns_pixels) {
        std::free(const_cast<void*>(texture->pixels));
    }

    delete texture;
}

IMGUI_IMPL_API ImFont* ImGui_ImplPSP_AddSystemFont(int font_index, const ImWchar* glyph_ranges)
{
    if (font_index < 0 || font_index > 15) {
        return nullptr;
    }

    ImFontConfig config;
    std::snprintf(config.Name, sizeof(config.Name), "PSP system font (ltn%d)", font_index);
    config.FontLoader = &psp_font_loader;
    config.FontData = &font_index;
    config.FontDataSize = sizeof(font_index);
    config.FontDataOwnedByAtlas = false;
    config.GlyphRanges = glyph_ranges;

    return ImGui::GetIO().Fonts->AddFont(&config);
}

IMGUI_IMPL_API bool ImGui_ImplPSP_Init()
{
    ImGuiIO& io = ImGui::GetIO();

    // Build the static font atlas through the same path as user textures
    unsigned char* pixels = nullptr;
    int width = 0, height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    font_texture = ImGui_ImplPSP_CreateTexture(pixels, width, height, GU_PSM_8888, false);
    if (font_texture == ImTextureID_Invalid) {
        return false;
    }
    io.Fonts->SetTexID(font_texture);

    io.BackendRendererName = "imgui_impl_pspgu";
    io.BackendPlatformName = "imgui_impl_psp";
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

    // Display size fixed on PSP
    io.DisplaySize = ImVec2(_psp_screen_width, _psp_screen_height);
    io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);

    // Init input
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

    return true;
}

IMGUI_IMPL_API void ImGui_ImplPSP_Shutdown()
{
    ImGuiIO& io = ImGui::GetIO();
    if (font_texture != ImTextureID_Invalid) {
        io.Fonts->SetTexID(ImTextureID_Invalid);
        ImGui_ImplPSP_DestroyTexture(font_texture);
        font_texture = ImTextureID_Invalid;
    }
    io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    io.BackendRendererName = nullptr;
    io.BackendPlatformName = nullptr;
}

IMGUI_IMPL_API void ImGui_ImplPSP_NewFrame()
{
    ImGuiIO& io = ImGui::GetIO();

    // Delta time
    u64 tick;
    sceRtcGetCurrentTick(&tick);
    static u64 last_tick = 0;
    if (last_tick == 0) {
        last_tick = tick;
    }
    const float delta_time = (float)(tick - last_tick) / (float)sceRtcGetTickResolution();
    last_tick = tick;
    io.DeltaTime = delta_time > 0.0f ? delta_time : 1.0f / 60.0f;

    SceCtrlData controller_pad { };
    sceCtrlReadBufferPositive(&controller_pad, 1);

    // Input
    float dx = (int)controller_pad.Lx - 128;
    float dy = (int)controller_pad.Ly - 128;
    if (std::abs(dx) < _psp_pad_deadzone) {
        dx = 0.f;
    }
    if (std::abs(dy) < _psp_pad_deadzone) {
        dy = 0.f;
    }
    mouse_position.x += dx * _psp_pad_speed * (1.0f / 128.0f);
    mouse_position.y += dy * _psp_pad_speed * (1.0f / 128.0f);
    if (mouse_position.x < 0.0f) {
        mouse_position.x = 0.0f;
    }
    if (mouse_position.y < 0.0f) {
        mouse_position.y = 0.0f;
    }
    if (mouse_position.x > 479.0f) {
        mouse_position.x = 479.0f;
    }
    if (mouse_position.y > 271.0f) {
        mouse_position.y = 271.0f;
    }
    io.AddMousePosEvent(mouse_position.x, mouse_position.y);
    io.AddMouseButtonEvent(0, controller_pad.Buttons & PSP_CTRL_CROSS);
    io.AddKeyEvent(ImGuiKey_GamepadDpadUp, controller_pad.Buttons & PSP_CTRL_UP);
    io.AddKeyEvent(ImGuiKey_GamepadDpadDown, controller_pad.Buttons & PSP_CTRL_DOWN);
    io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, controller_pad.Buttons & PSP_CTRL_LEFT);
    io.AddKeyEvent(ImGuiKey_GamepadDpadRight, controller_pad.Buttons & PSP_CTRL_RIGHT);
    io.AddKeyEvent(ImGuiKey_GamepadFaceDown, controller_pad.Buttons & PSP_CTRL_CROSS);
    io.AddKeyEvent(ImGuiKey_GamepadFaceRight, controller_pad.Buttons & PSP_CTRL_CIRCLE);
    io.AddKeyEvent(ImGuiKey_GamepadFaceLeft, controller_pad.Buttons & PSP_CTRL_SQUARE);
    io.AddKeyEvent(ImGuiKey_GamepadFaceUp, controller_pad.Buttons & PSP_CTRL_TRIANGLE);
}

IMGUI_IMPL_API void ImGui_ImplPSP_RenderDrawData(ImDrawData* draw_data)
{
    if (!draw_data || draw_data->TotalVtxCount == 0 || font_texture == ImTextureID_Invalid) {
        return;
    }

    // GU state
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDepthMask(GU_TRUE);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);

    // No extra scaling/offset on texture
    sceGuTexScale(1.0f, 1.0f);
    sceGuTexOffset(0.0f, 0.0f);

    const _psp_texture* bound_texture = nullptr;
    for (int n = 0; n < draw_data->CmdListsCount; n++) {
        const ImDrawList* draw_list = draw_data->CmdLists[n];

        for (int command_index = 0; command_index < draw_list->CmdBuffer.Size; ++command_index) {
            const ImDrawCmd* draw_command = &draw_list->CmdBuffer[command_index];
            if (draw_command->UserCallback) {
                draw_command->UserCallback(draw_list, draw_command);
                bound_texture = nullptr;
                continue;
            }

            // Clip rectangle directly in screen space
            ImVec4 clip_rectangle = draw_command->ClipRect;
            int clip_x1 = (int)clip_rectangle.x;
            int clip_y1 = (int)clip_rectangle.y;
            int clip_x2 = (int)clip_rectangle.z;
            int clip_y2 = (int)clip_rectangle.w;
            if (clip_x1 < 0) {
                clip_x1 = 0;
            }
            if (clip_y1 < 0) {
                clip_y1 = 0;
            }
            if (clip_x2 > _psp_screen_width) {
                clip_x2 = _psp_screen_width;
            }
            if (clip_y2 > _psp_screen_height) {
                clip_y2 = _psp_screen_height;
            }
            if (clip_x2 <= clip_x1 || clip_y2 <= clip_y1) {
                continue;
            }

            const ImTextureID texture_id = draw_command->GetTexID();
            if (texture_id == ImTextureID_Invalid) {
                continue;
            }
            const _psp_texture* texture = reinterpret_cast<const _psp_texture*>(texture_id);
            if (bound_texture != texture) {
                if (!bound_texture || bound_texture->pixel_format != texture->pixel_format || bound_texture->swizzled != texture->swizzled) {
                    sceGuTexMode(texture->pixel_format, 0, 0, texture->swizzled ? GU_TRUE : GU_FALSE);
                }
                sceGuTexImage(0, texture->gu_width, texture->gu_height, texture->stride, texture->pixels);
                bound_texture = texture;
            }

            // GU expects the scissor size from its origin
            sceGuScissor(clip_x1, clip_y1, clip_x2 - clip_x1, clip_y2 - clip_y1);
            const int index_count = draw_command->ElemCount;
            _psp_vertex* vertices = (_psp_vertex*)sceGuGetMemory(index_count * sizeof(_psp_vertex));
            if (!vertices) {
                return;
            }

            const ImDrawVert* vertex_buffer = draw_list->VtxBuffer.Data + draw_command->VtxOffset;
            const ImDrawIdx* index_buffer = draw_list->IdxBuffer.Data + draw_command->IdxOffset;
            for (int index = 0; index < index_count; ++index) {
                ImDrawIdx idx = index_buffer[index];
                const ImDrawVert& vertex = vertex_buffer[idx];

                // Screen-space position
                vertices[index].x = (vertex.pos.x - draw_data->DisplayPos.x) * draw_data->FramebufferScale.x;
                vertices[index].y = (vertex.pos.y - draw_data->DisplayPos.y) * draw_data->FramebufferScale.y;
                vertices[index].z = 0.0f;

                // UV in texels
                vertices[index].u = vertex.uv.x * (float)texture->width;
                vertices[index].v = vertex.uv.y * (float)texture->height;

                vertices[index].color = vertex.col;
            }

            // Not indexed triangles
            sceGuDrawArray(
                GU_TRIANGLES,
                GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D,
                index_count,
                nullptr,
                vertices);
        }
    }
}
