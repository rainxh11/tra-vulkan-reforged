#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>

#include "tra_geometry.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace {

struct RendererTweaks {
    bool borderless = true;
    bool rayTracing = true;
    // Dedicated switch for path-traced lighting in the normal game view.
    bool pathTracing = true;
    // Ray grid density as a percentage of the render resolution.
    // 25 means a 640x360 grid at 1440p. Clamped to 1..100.
    unsigned gridPercent = 25;
    // Diagnostic overlay selector. Empty/"off" means the normal view.
    std::string rayTracingView = "off";
    bool useRadeon = true;
    bool rayDenoise = true;
    bool fidelityFxGi = true;
};

RendererTweaks read_renderer_tweaks(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (input) {
        try {
            const auto config = toml::parse(input);
            const auto percent = config["raytracing"]["grid_resolution_percent"].value_or(25);
            return {
                config["display"]["borderless_fullscreen"].value_or(true),
                config["raytracing"]["enabled"].value_or(true),
                config["raytracing"]["pathtracing"].value_or(true),
                unsigned(std::clamp<int64_t>(percent, 1, 100)),
                config["raytracing"]["debug_view"].value_or(std::string{"off"}),
                config["raytracing"]["backend"].value_or(std::string{"radeon"}) == "radeon",
                config["raytracing"]["denoise"].value_or(true),
                config["raytracing"]["fidelityfx_gi"].value_or(true)
            };
        } catch (const toml::parse_error&) {
            OutputDebugStringA("TRA: invalid tweaks.toml, using renderer defaults\n");
        }
    }
    return {};
}

struct Backend {
    HMODULE module = nullptr;
    tra::geometry::Settings geometry;

    Backend() {
        std::array<wchar_t, 32768> path{};
        const auto length = GetModuleFileNameW(
            reinterpret_cast<HMODULE>(&__ImageBase), path.data(), static_cast<DWORD>(path.size()));
        if (!length || length >= path.size())
            return;
        const auto directory = std::filesystem::path(path.data()).parent_path();
        const auto userData = directory / "user_data";
        geometry = tra::geometry::read_settings(userData / "geometry.toml");
        const auto tweaks = read_renderer_tweaks(userData / "tweaks.toml");
        SetEnvironmentVariableW(L"TRA_EXCLUSIVE_FULLSCREEN", tweaks.borderless ? nullptr : L"1");
        SetEnvironmentVariableW(L"TRA_RT_SCENE_CAPTURE", tweaks.rayTracing ? L"1" : nullptr);
        const bool diagnostic = tweaks.rayTracingView == "ao" ||
            tweaks.rayTracingView == "albedo" || tweaks.rayTracingView == "lighting";
        // The normal game view is path-traced when the dedicated switch is on.
        // "pathtrace" stays accepted as a legacy alias that forces it on.
        // The dedicated switch is authoritative: a legacy "pathtrace" view
        // value does not override pathtracing = false. Diagnostics take
        // precedence over the normal path-traced view.
        const bool pathTrace = tweaks.rayTracing && tweaks.pathTracing && !diagnostic;
        const wchar_t* rayView = nullptr;
        if (diagnostic) {
            if (tweaks.rayTracingView == "ao")
                rayView = L"ao";
            else if (tweaks.rayTracingView == "albedo")
                rayView = L"albedo";
            else if (tweaks.rayTracingView == "lighting")
                rayView = L"lighting";
        } else if (pathTrace) {
            rayView = L"pathtrace";
        }
        SetEnvironmentVariableW(L"TRA_RT_VIEW", rayView);
        SetEnvironmentVariableW(L"TRA_RT_BACKEND", rayView && tweaks.useRadeon ? L"radeon" : nullptr);
        SetEnvironmentVariableW(L"TRA_RT_RAW_PATH", rayView && !tweaks.rayDenoise ? L"1" : nullptr);
        SetEnvironmentVariableW(L"TRA_RT_BRIXELIZER",
            pathTrace && tweaks.useRadeon && tweaks.fidelityFxGi ? L"1" : nullptr);
        SetEnvironmentVariableW(L"TRA_RT_GRID_PERCENT", std::to_wstring(tweaks.gridPercent).c_str());
        // Transfer settings to the Vulkan world path before creating a device.
        // The ray-traced BVH is built from undisplaced static geometry, so the
        // path tracer disables tessellation to keep depth and rays aligned.
        if (geometry.world_tessellation && !pathTrace) {
            const auto options = std::to_wstring(geometry.world_level) + L":" + std::to_wstring(geometry.world_relief);
            SetEnvironmentVariableW(L"TRA_WORLD_TESSELLATION", options.c_str());
        } else {
            SetEnvironmentVariableW(L"TRA_WORLD_TESSELLATION", nullptr);
        }
        module = LoadLibraryExW((directory / L"d3d9_dxvk.dll").c_str(), nullptr,
                               LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        char message[96];
        std::snprintf(message, sizeof(message), "TRA geometry proxy: subdivisions=%u, DXVK %s\n",
                      geometry.subdivisions, module ? "loaded" : "unavailable");
        OutputDebugStringA(message);
    }
};

const Backend& backend() {
    // The backend stays loaded for the life of the process so its COM objects
    // and exported functions remain valid after the factory returns.
    static const Backend instance;
    return instance;
}

template<typename Function>
Function find_backend_export(const char* name) {
    const auto module = backend().module;
    return module ? reinterpret_cast<Function>(GetProcAddress(module, name)) : nullptr;
}

} // namespace

extern "C" IDirect3D9* WINAPI TraCreate9(UINT version) noexcept {
    try {
        const auto create = find_backend_export<decltype(&Direct3DCreate9)>("Direct3DCreate9");
        return create ? create(version) : nullptr;
    } catch (...) {
        return nullptr;
    }
}

extern "C" HRESULT WINAPI TraCreate9Ex(UINT version, IDirect3D9Ex** result) noexcept {
    if (!result)
        return E_POINTER;
    *result = nullptr;
    try {
        const auto create = find_backend_export<decltype(&Direct3DCreate9Ex)>("Direct3DCreate9Ex");
        return create ? create(version, result) : D3DERR_NOTAVAILABLE;
    } catch (...) {
        return D3DERR_NOTAVAILABLE;
    }
}
