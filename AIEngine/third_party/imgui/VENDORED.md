# Dear ImGui (vendored subset)

- Upstream: https://github.com/ocornut/imgui
- Branch: `docking`
- Commit: `59cd7ca` (2026-12-16, `IMGUI_VERSION "1.93.2 WIP"`)
- License: MIT (see `LICENSE.txt`)

Only the files required to build AIEngine Studio (Win32 + Direct3D 12 backend) are vendored:

- `imgui.h`, `imgui_internal.h`, `imconfig.h`
- `imgui.cpp`, `imgui_draw.cpp`, `imgui_tables.cpp`, `imgui_widgets.cpp`
- `imstb_rectpack.h`, `imstb_textedit.h`, `imstb_truetype.h`
- `backends/imgui_impl_win32.{h,cpp}`, `backends/imgui_impl_dx12.{h,cpp}`

Build options: `IMGUI_DISABLE_OBSOLETE_FUNCTIONS` is NOT defined; `io.ConfigFlags |= ImGuiConfigFlags_DockingEnable` is used.
Textures: ImGui 1.92+ uses `ImTextureRef`; the DX12 backend identifies user textures by
`D3D12_GPU_DESCRIPTOR_HANDLE` stored in `ImTextureID` (see `ImGui::Image`).
