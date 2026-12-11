#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspgu.h>
#include <pspkernel.h>
#include <psputils.h>

#include "imgui.h"
#include "backends/imgui_impl_psp.h"

PSP_MODULE_INFO("imgui_psp_demo", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);

#define BUFFER_WIDTH 512
#define SCREEN_WIDTH 480
#define SCREEN_HEIGHT 272

// GU command list
static unsigned int __attribute__((aligned(16))) gu_command_list[262144];

int _exit_callback(int arg1, int arg2, void* common)
{
    sceKernelExitGame();
    return 0;
}

int _callback_thread(SceSize args, void* argp)
{
    const int cbid = sceKernelCreateCallback("exit_callback", _exit_callback, nullptr);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

// Vincent van Gogh, Wheat Field with Cypresses (1889). The Met, Public Domain.
// https://www.metmuseum.org/art/collection/search/436535
static constexpr int image_width = 240;
static constexpr int image_height = 191;
static constexpr int image_gu_width = 256;
static constexpr int image_gu_height = 256;
extern "C" const unsigned char wheat_field_pixels[image_gu_width * image_gu_height * 2];

static ImTextureID create_demo_image()
{
    sceKernelDcacheWritebackRange(wheat_field_pixels, sizeof(wheat_field_pixels));
    return ImGui_ImplPSP_WrapTexture(wheat_field_pixels, image_width, image_height,
        image_gu_width, image_gu_height, image_gu_width, GU_PSM_5650);
}

int main()
{
    // Init debug
    pspDebugScreenInit();

    // Init callbacks
    const int thread_id = sceKernelCreateThread("update_thread", _callback_thread, 0x11, 0xFA0, 0, 0);
    if (thread_id >= 0) {
        sceKernelStartThread(thread_id, 0, nullptr);
    }

    // Init GU
    sceGuInit();
    sceGuStart(GU_DIRECT, gu_command_list);
    sceGuDrawBuffer(GU_PSM_8888, (void*)0, BUFFER_WIDTH);
    sceGuDispBuffer(SCREEN_WIDTH, SCREEN_HEIGHT, (void*)(BUFFER_WIDTH * SCREEN_HEIGHT * 4), BUFFER_WIDTH);
    sceGuDepthBuffer((void*)(2 * BUFFER_WIDTH * SCREEN_HEIGHT * 4), BUFFER_WIDTH);
    sceGuOffset(2048 - (SCREEN_WIDTH / 2), 2048 - (SCREEN_HEIGHT / 2));
    sceGuViewport(2048, 2048, SCREEN_WIDTH, SCREEN_HEIGHT);
    sceGuScissor(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDepthMask(GU_TRUE);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuFinish();
    sceGuSync(0, 0);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);

    // Init ImGui
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    io.MouseDrawCursor = true;
    ImGui::StyleColorsDark();
    ImGui::GetStyle().FontSizeBase = 13.0f; // Match ImGui default font size
    ImFont* system_font = ImGui_ImplPSP_AddSystemFont();
    io.FontDefault = system_font;
    if (!ImGui_ImplPSP_Init()) {
        pspDebugScreenPrintf("Impossible to init PSP ImGui backend");
        ImGui::DestroyContext();
        sceGuTerm();
        sceKernelExitGame();
        return 0;
    }
    const ImTextureID image = create_demo_image();
    if (image == ImTextureID_Invalid) {
        pspDebugScreenPrintf("Impossible to create demo texture");
        ImGui_ImplPSP_Shutdown();
        ImGui::DestroyContext();
        sceGuTerm();
        sceKernelExitGame();
        return 0;
    }

    // Loop
    bool running = true;
    while (running) {

        ImGui_ImplPSP_NewFrame();
        ImGui::NewFrame();
        ImGui::ShowDemoWindow();
        ImGui::SetNextWindowPos(ImVec2(16, 16), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Wheat Field with Cypresses", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Image(image, ImVec2(image_width, image_height));
        }
        ImGui::End();
        ImGui::Render();
        ImDrawData* draw_data = ImGui::GetDrawData();

        sceGuStart(GU_DIRECT, gu_command_list);
        sceGuClearColor(0xFF0000FF);
        sceGuClear(GU_COLOR_BUFFER_BIT);

        ImGui_ImplPSP_RenderDrawData(draw_data);

        sceGuFinish();
        sceGuSync(0, 0);
        sceDisplayWaitVblankStart();
        sceGuSwapBuffers();
    }

    ImGui_ImplPSP_DestroyTexture(image);
    ImGui_ImplPSP_Shutdown();
    ImGui::DestroyContext();
    sceGuTerm();
    sceKernelExitGame();
    return 0;
}
