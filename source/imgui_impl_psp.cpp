#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <new>

#include <pspctrl.h>
#include <pspgu.h>
#include <psprtc.h>
#include <psputils.h>

#include "backends/imgui_impl_psp.h"
#include "imgui.h"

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

constexpr int _psp_screen_width = 480;
constexpr int _psp_screen_height = 272;
constexpr int _psp_pad_deadzone = 20;
constexpr float _psp_pad_speed = 5.0f;
constexpr int _psp_max_texture_size = 512;
constexpr int _psp_max_texture_stride = 1024;
constexpr int _psp_texture_alignment = 16;
constexpr int _psp_swizzle_block_height = 8;

static ImTextureID _font_texture = ImTextureID_Invalid;
static ImVec2 _mouse_position(240, 136); // Center

static int _next_pot(const int v)
{
    int _result = 1;
    while (_result < v) {
        _result <<= 1;
    }
    return _result;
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

IMGUI_IMPL_API bool ImGui_ImplPSP_Init()
{
    ImGuiIO& _io = ImGui::GetIO();

    // Build the static font atlas through the same path as user textures
    unsigned char* pixels = nullptr;
    int width = 0, height = 0;
    _io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    _font_texture = ImGui_ImplPSP_CreateTexture(pixels, width, height, GU_PSM_8888, false);
    if (_font_texture == ImTextureID_Invalid) {
        return false;
    }
    _io.Fonts->SetTexID(_font_texture);

    _io.BackendRendererName = "imgui_impl_pspgu";
    _io.BackendPlatformName = "imgui_impl_psp";
    _io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

    // Display size fixed on PSP
    _io.DisplaySize = ImVec2(_psp_screen_width, _psp_screen_height);
    _io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);

    // Init input
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

    return true;
}

IMGUI_IMPL_API void ImGui_ImplPSP_Shutdown()
{
    ImGuiIO& _io = ImGui::GetIO();
    if (_font_texture != ImTextureID_Invalid) {
        _io.Fonts->SetTexID(ImTextureID_Invalid);
        ImGui_ImplPSP_DestroyTexture(_font_texture);
        _font_texture = ImTextureID_Invalid;
    }
    _io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    _io.BackendRendererName = nullptr;
    _io.BackendPlatformName = nullptr;
}

IMGUI_IMPL_API void ImGui_ImplPSP_NewFrame()
{
    ImGuiIO& _io = ImGui::GetIO();

    // Delta time
    u64 _tick;
    sceRtcGetCurrentTick(&_tick);
    static u64 _last_tick = 0;
    if (_last_tick == 0) {
        _last_tick = _tick;
    }
    const float _delta_time = (float)(_tick - _last_tick) / (float)sceRtcGetTickResolution();
    _last_tick = _tick;
    _io.DeltaTime = _delta_time > 0.0f ? _delta_time : 1.0f / 60.0f;

    SceCtrlData _controller_pad { };
    sceCtrlReadBufferPositive(&_controller_pad, 1);

    // Input
    float _dx = (int)_controller_pad.Lx - 128;
    float _dy = (int)_controller_pad.Ly - 128;
    if (std::abs(_dx) < _psp_pad_deadzone) {
        _dx = 0.f;
    }
    if (std::abs(_dy) < _psp_pad_deadzone) {
        _dy = 0.f;
    }
    _mouse_position.x += _dx * _psp_pad_speed * (1.0f / 128.0f);
    _mouse_position.y += _dy * _psp_pad_speed * (1.0f / 128.0f);
    if (_mouse_position.x < 0.0f) {
        _mouse_position.x = 0.0f;
    }
    if (_mouse_position.y < 0.0f) {
        _mouse_position.y = 0.0f;
    }
    if (_mouse_position.x > 479.0f) {
        _mouse_position.x = 479.0f;
    }
    if (_mouse_position.y > 271.0f) {
        _mouse_position.y = 271.0f;
    }
    _io.AddMousePosEvent(_mouse_position.x, _mouse_position.y);
    _io.AddMouseButtonEvent(0, _controller_pad.Buttons & PSP_CTRL_CROSS);
    _io.AddKeyEvent(ImGuiKey_GamepadDpadUp, _controller_pad.Buttons & PSP_CTRL_UP);
    _io.AddKeyEvent(ImGuiKey_GamepadDpadDown, _controller_pad.Buttons & PSP_CTRL_DOWN);
    _io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, _controller_pad.Buttons & PSP_CTRL_LEFT);
    _io.AddKeyEvent(ImGuiKey_GamepadDpadRight, _controller_pad.Buttons & PSP_CTRL_RIGHT);
    _io.AddKeyEvent(ImGuiKey_GamepadFaceDown, _controller_pad.Buttons & PSP_CTRL_CROSS);
    _io.AddKeyEvent(ImGuiKey_GamepadFaceRight, _controller_pad.Buttons & PSP_CTRL_CIRCLE);
    _io.AddKeyEvent(ImGuiKey_GamepadFaceLeft, _controller_pad.Buttons & PSP_CTRL_SQUARE);
    _io.AddKeyEvent(ImGuiKey_GamepadFaceUp, _controller_pad.Buttons & PSP_CTRL_TRIANGLE);
}

IMGUI_IMPL_API void ImGui_ImplPSP_RenderDrawData(ImDrawData* draw_data)
{
    if (!draw_data || draw_data->TotalVtxCount == 0 || _font_texture == ImTextureID_Invalid) {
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
        const ImDrawList* _draw_list = draw_data->CmdLists[n];

        for (int _command_index = 0; _command_index < _draw_list->CmdBuffer.Size; ++_command_index) {
            const ImDrawCmd* _draw_command = &_draw_list->CmdBuffer[_command_index];
            if (_draw_command->UserCallback) {
                _draw_command->UserCallback(_draw_list, _draw_command);
                bound_texture = nullptr;
                continue;
            }

            // Clip rectangle directly in screen space
            ImVec4 _clip_rectangle = _draw_command->ClipRect;
            int _clip_x1 = (int)_clip_rectangle.x;
            int _clip_y1 = (int)_clip_rectangle.y;
            int _clip_x2 = (int)_clip_rectangle.z;
            int _clip_y2 = (int)_clip_rectangle.w;
            if (_clip_x1 < 0) {
                _clip_x1 = 0;
            }
            if (_clip_y1 < 0) {
                _clip_y1 = 0;
            }
            if (_clip_x2 > _psp_screen_width) {
                _clip_x2 = _psp_screen_width;
            }
            if (_clip_y2 > _psp_screen_height) {
                _clip_y2 = _psp_screen_height;
            }
            if (_clip_x2 <= _clip_x1 || _clip_y2 <= _clip_y1) {
                continue;
            }

            const ImTextureID texture_id = _draw_command->GetTexID();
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
            sceGuScissor(_clip_x1, _clip_y1, _clip_x2 - _clip_x1, _clip_y2 - _clip_y1);
            const int _index_count = _draw_command->ElemCount;
            _psp_vertex* _vertices = (_psp_vertex*)sceGuGetMemory(_index_count * sizeof(_psp_vertex));
            if (!_vertices) {
                return;
            }

            const ImDrawVert* _vertex_buffer = _draw_list->VtxBuffer.Data + _draw_command->VtxOffset;
            const ImDrawIdx* _index_buffer = _draw_list->IdxBuffer.Data + _draw_command->IdxOffset;
            for (int _index = 0; _index < _index_count; ++_index) {
                ImDrawIdx idx = _index_buffer[_index];
                const ImDrawVert& _vertex = _vertex_buffer[idx];

                // Screen-space position
                _vertices[_index].x = (_vertex.pos.x - draw_data->DisplayPos.x) * draw_data->FramebufferScale.x;
                _vertices[_index].y = (_vertex.pos.y - draw_data->DisplayPos.y) * draw_data->FramebufferScale.y;
                _vertices[_index].z = 0.0f;

                // UV in texels
                _vertices[_index].u = _vertex.uv.x * (float)texture->width;
                _vertices[_index].v = _vertex.uv.y * (float)texture->height;

                _vertices[_index].color = _vertex.col;
            }

            // Not indexed triangles
            sceGuDrawArray(
                GU_TRIANGLES,
                GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D,
                _index_count,
                nullptr,
                _vertices);
        }
    }
}
