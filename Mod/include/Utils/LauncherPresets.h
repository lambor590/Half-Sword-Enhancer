#pragma once

#include <string>

/// What the launcher does with saved presets.
namespace LauncherPresets {
    enum class Use : unsigned char { Equip, Spawn };

    /// What can be changed in each kind of preset, as JSON.
    [[nodiscard]] std::string Describe();

    /// The bridge's own thread. Empty once it is done, else the reason it is not.
    [[nodiscard]] std::string Apply(const std::string& kind, const std::string& id, Use use);
}
