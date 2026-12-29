#pragma once

#include <optional>
#include <string>

/// What the launcher sees of the menu and does with it. The menu belongs to the render thread, so a request
/// waits for the next frame.
namespace LauncherRemote {
    /// Any other thread. Nothing when `request` is not about the menu.
    [[nodiscard]] std::optional<std::string> Answer(const std::string& request);
    /// Render thread, once per frame after the menu is built.
    void Pump();
    /// Render thread. Leaves the menu's features and what presets hold where the launcher finds them.
    void SaveCatalog();
    /// Render thread. Takes the fight the launcher left before starting the game, if there is one.
    void ExpectFight();
    /// Refuses requests from now on, and the one that waits.
    void Close() noexcept;
    void Open() noexcept;
}
