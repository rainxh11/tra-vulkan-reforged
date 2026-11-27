#pragma once

#include "vendor/toml.hpp"
#include "tra_subdivision.hpp"

#include <filesystem>
#include <fstream>

namespace tra::geometry {

struct Settings {
    unsigned subdivisions = 4;
    bool lara_mesh_8x = false;
    bool world_tessellation = false;
    unsigned world_level = 4;
    unsigned world_relief = 35;
};

inline Settings read_settings(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    Settings settings;
    if (!input)
        return settings;
    try {
        const auto config = toml::parse(input);
        const auto* level = config["geometry"]["subdivisions"].as_integer();
        if (level && level->get() >= 1 && level->get() <= max_subdivision_levels)
            settings.subdivisions = static_cast<unsigned>(level->get());
        if (const auto* enabled = config["geometry"]["lara_mesh_8x"].as_boolean())
            settings.lara_mesh_8x = enabled->get();
        const auto world = config["world"];
        if (const auto* enabled = world["enabled"].as_boolean())
            settings.world_tessellation = enabled->get();
        if (const auto* tessellation = world["level"].as_integer();
            tessellation && tessellation->get() >= 1 && tessellation->get() <= 6)
            settings.world_level = static_cast<unsigned>(tessellation->get());
        if (const auto* relief = world["relief"].as_integer();
            relief && relief->get() >= 0 && relief->get() <= 100)
            settings.world_relief = static_cast<unsigned>(relief->get());
    } catch (const toml::parse_error&) {
        // Keep the default if the user is in the middle of editing the file.
    }
    return settings;
}

} // namespace tra::geometry
