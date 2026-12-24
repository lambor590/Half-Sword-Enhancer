#pragma once

#include <functional>
#include <span>

#include "Menu/Keybind.h"

struct OptionChoice {
    const char* name;
    double value;
};

/// A setting a section draws itself. Listing it here lets the launcher show and change it too.
struct SectionOption {
    const char* group;
    const char* configSection;
    KeybindParam param;
    std::function<void()> onChanged;
    std::span<const OptionChoice> choices{};
};
