#pragma once

#include <array>
#include <bitset>
#include <vector>

#include "Menu/Section.h"
#include "Menu/SectionOption.h"

class GraphicsSection : public Section {
public:
    static constexpr SectionDefinition SECTION{
        MenuTab::Settings, "Graphics", "Change image quality and game performance."
    };

    // Resolution scale, then the scalability groups, in the order of the section's rows.
    using Values = std::array<int, 6>;

    explicit GraphicsSection(ModContext& ctx);
    void OnOpen() override;
    void Render() override;
    static void ApplyOnStartup();
    std::span<const SectionOption> GetOptions() override;

private:
    bool applyOnStartup;
    // What the game runs with, not what was last saved.
    Values values{};
    std::vector<SectionOption> options;

    void TakeReading();
    void Choose(std::bitset<std::tuple_size_v<Values>> changed);
    void SaveStartup();
};
