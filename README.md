# Dear ImGui for PSP

A PSPSDK platform and GU renderer backend for Dear ImGui 1.92.5 (docking). It supports analog stick mouse input, gamepad navigation, images, and the PSP firmware fonts.

## Build

Install [PSPDEV](https://pspdev.github.io/) and `libintrafont` (`psp-pacman -S libintrafont`). Use `-DIMGUIPSP_BUILD_DEMO=ON` to configure the demo executable. Use `-DBUILD_PRX=ON` and `-DENC_PRX=ON` to build executables for vanilla firmware.

## Usage

Link the CMake target `imgui` and include `<backends/imgui_impl_psp.h>`. For an installed library, use `psp-pkg-config --static --cflags --libs imgui` alongside your PSP SDK link flags.

Initialize the GU and create an ImGui context before calling `ImGui_ImplPSP_Init()`. Call `ImGui_ImplPSP_NewFrame()` before `ImGui::NewFrame()`, and call `ImGui_ImplPSP_RenderDrawData()` inside an active GU display list.

Use `ImGui_ImplPSP_CreateTexture()` to upload raw pixels or `ImGui_ImplPSP_WrapTexture()` to use an existing GU buffer. Pass the returned ID to `ImGui::Image()`. Textures support dimensions up to 512 × 512.

Before backend init, call `ImGui_ImplPSP_AddSystemFont()` and assign the returned font to `ImGui::GetIO().FontDefault` if it loaded. The default face is `flash0:/font/ltn0.pgf`.

Finish and submit the last GU list before destroying textures with `ImGui_ImplPSP_DestroyTexture()` and calling `ImGui_ImplPSP_Shutdown()`. Shut down the backend before `sceGuTerm()`.

## License

The backend is [MIT licensed](LICENSE). 
Firmware font support uses [intraFont](https://github.com/pspdev/libintraFont) under CC BY-SA 3.0. The demo painting is Vincent van Gogh's [*Wheat Field with Cypresses*](https://www.metmuseum.org/art/collection/search/436535), provided in the public domain by The Met.
