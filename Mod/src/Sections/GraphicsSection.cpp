#include "Menu/Sections/Settings/GraphicsSection.h"

#include <atomic>
#include <format>
#include <mutex>
#include <optional>
#include <utility>

#include "ConfigManager.h"
#include "Core/ModContext.h"
#include "Hooks/GameHook.h"
#include "Utils/GuiUtils.h"

#include "SDK/Engine_classes.hpp"

namespace {
    struct SettingInfo {
        const char* label;
        const char* configKey;
        const wchar_t* command;
    };

    constexpr const char* CONFIG_SECTION = "Graphics";
    constexpr std::array<const char*, 5> QUALITY_LEVELS = {"Low", "Medium", "High", "Epic", "Cinematic"};
    constexpr std::array<SettingInfo, 6> SETTING_INFO = {{
        {"Resolution Scale (%)", "render_scale", L"r.ScreenPercentage"},
        {"Shadow Quality", "sg_shadow_quality", L"sg.ShadowQuality"},
        {"Lighting Quality", "sg_global_illumination_quality", L"sg.GlobalIlluminationQuality"},
        {"Reflection Quality", "sg_reflection_quality", L"sg.ReflectionQuality"},
        {"Image Effects Quality", "sg_post_process_quality", L"sg.PostProcessQuality"},
        {"Effects Quality", "sg_effects_quality", L"sg.EffectsQuality"},
    }};

    std::mutex readingMutex;
    std::optional<GraphicsSection::Values> reading;
    // Only the newest reading counts, so one asked for before a change cannot undo what the menu shows.
    std::atomic<std::uint32_t> newestReading{0};

    void ReadGameValues(std::uint32_t round) {
        GraphicsSection::Values read{};
        for (std::size_t index = 0; index < SETTING_INFO.size(); ++index)
            read[index] =
                SDK::UKismetSystemLibrary::GetConsoleVariableIntValue(SDK::FString(SETTING_INFO[index].command));
        std::scoped_lock lock(readingMutex);
        if (round == newestReading.load(std::memory_order_acquire)) reading = read;
    }

    void RequestReading() {
        const auto round = newestReading.fetch_add(1, std::memory_order_acq_rel) + 1;
        (void)GameHook::QueueAction([round](const RuntimeContextSnapshot&) { ReadGameValues(round); });
    }

    void ForgetReading() {
        std::scoped_lock lock(readingMutex);
        newestReading.fetch_add(1, std::memory_order_acq_rel);
        reading.reset();
    }

    // What the person never chose here stays as the game has it.
    std::optional<int> ChosenValue(std::size_t index) {
        const int value = ConfigManager::Get().GetInt(CONFIG_SECTION, SETTING_INFO[index].configKey, -1);
        return value < 0 ? std::nullopt : std::optional(value);
    }

    void ApplySetting(SDK::UWorld* world, std::size_t index, int value) {
        SDK::UKismetSystemLibrary::ExecuteConsoleCommand(
            world, SDK::FString(std::format(L"{} {}", SETTING_INFO[index].command, value).c_str()), nullptr
        );
    }
}

GraphicsSection::GraphicsSection(ModContext& ctx) :
    Section(ctx, SECTION), applyOnStartup(ConfigManager::Get().GetBool(CONFIG_SECTION, "apply_on_startup", false)) {
    static constexpr auto LEVELS = [] {
        std::array<OptionChoice, QUALITY_LEVELS.size()> choices{};
        for (size_t index = 0; index < choices.size(); ++index)
            choices[index] = {QUALITY_LEVELS[index], static_cast<double>(index)};
        return choices;
    }();
    for (size_t index = 0; index < SETTING_INFO.size(); ++index) {
        const bool scale = index == 0;
        const auto& info = SETTING_INFO[index];
        options.push_back({
            .group = "Graphics",
            .configSection = CONFIG_SECTION,
            .param = KeybindParam(
                info.configKey, info.label, &values[index], scale ? 1 : 0,
                scale ? 400 : static_cast<int>(LEVELS.size()) - 1, scale ? "100 = native resolution" : ""
            ),
            .onChanged = [this, index] { Choose(std::bitset<6>{1ull << index}); },
            .choices = scale ? std::span<const OptionChoice>{} : LEVELS,
        });
    }
    options.push_back({
        .group = "Graphics",
        .configSection = CONFIG_SECTION,
        .param = KeybindParam("apply_on_startup", "Use Every Time", &applyOnStartup),
        .onChanged = [this] { SaveStartup(); },
    });
}

void GraphicsSection::OnOpen() {
    RequestReading();
}

std::span<const SectionOption> GraphicsSection::GetOptions() {
    // The launcher asks again and again, so it gets each reading the next time.
    TakeReading();
    RequestReading();
    return options;
}

void GraphicsSection::TakeReading() {
    // Not under a slider that is being dragged.
    if (ImGui::IsAnyItemActive()) return;
    std::scoped_lock lock(readingMutex);
    if (const auto read = std::exchange(reading, std::nullopt)) values = *read;
}

void GraphicsSection::Render() {
    TakeReading();
    std::bitset<SETTING_INFO.size()> changed;

    ImGui::SeparatorText("Quick Profiles");
    ImGui::TextDisabled("Choose the overall balance between visual quality and performance.");
    ImGui::Spacing();

    const auto applyProfile = [&](const char* label, int renderScale, int quality) {
        if (!GuiUtils::Button(label)) return;
        values.fill(quality);
        values[0] = renderScale;
        changed.set();
    };
    applyProfile("Performance", 75, 0);
    (void)GuiUtils::SameLineIfFitsButton("Balanced");
    applyProfile("Balanced", 100, 2);
    (void)GuiUtils::SameLineIfFitsButton("Maximum");
    applyProfile("Maximum", 100, 4);

    ImGui::SeparatorText("Custom Settings");
    ImGui::SetNextItemWidth(GuiUtils::K_DRAG_WIDTH);
    if (GuiUtils::DebouncedDragInt(SETTING_INFO.front().label, &values[0], 1.0f, 1, 400)) changed.set(0);
    GuiUtils::HelpTooltip(
        "100% uses the game's normal resolution. Higher values look sharper but may reduce performance."
    );

    ImGui::Spacing();

    static float qualityComboW =
        GuiUtils::CalcComboWidth(QUALITY_LEVELS.data(), static_cast<int>(QUALITY_LEVELS.size()));
    for (size_t index = 1; index < SETTING_INFO.size(); ++index) {
        GuiUtils::PrepareNextCombo(qualityComboW);
        if (ImGui::Combo(
                SETTING_INFO[index].label, &values[index], QUALITY_LEVELS.data(),
                static_cast<int>(QUALITY_LEVELS.size())
            ))
            changed.set(index);
    }

    ImGui::SeparatorText("Startup");
    if (GuiUtils::CheckboxWithTooltip(
            "Use Every Time", &applyOnStartup, "Sets what you changed here again each time the game starts."
        ))
        SaveStartup();

    if (changed.any()) [[unlikely]]
        Choose(changed);
}

void GraphicsSection::Choose(std::bitset<std::tuple_size_v<Values>> changed) {
    ForgetReading();
    auto& config = ConfigManager::Get();
    config.BatchSave([&] {
        for (std::size_t index = 0; index < SETTING_INFO.size(); ++index)
            if (changed[index]) config.SetInt(CONFIG_SECTION, SETTING_INFO[index].configKey, values[index]);
    });
    GameHook::QueueAction([chosen = values, changed](const RuntimeContextSnapshot& runtime) {
        if (!runtime.world) return;
        for (std::size_t index = 0; index < SETTING_INFO.size(); ++index)
            if (changed[index]) ApplySetting(runtime.world, index, chosen[index]);
    });
}

void GraphicsSection::SaveStartup() {
    auto& config = ConfigManager::Get();
    config.BatchSave([&] {
        config.SetBool(CONFIG_SECTION, "apply_on_startup", applyOnStartup);
        for (std::size_t index = 0; index < SETTING_INFO.size(); ++index)
            if (ChosenValue(index)) config.SetInt(CONFIG_SECTION, SETTING_INFO[index].configKey, values[index]);
    });
}

void GraphicsSection::ApplyOnStartup() {
    const auto round = newestReading.fetch_add(1, std::memory_order_acq_rel) + 1;
    GameHook::QueueAction([round](const RuntimeContextSnapshot& runtime) {
        if (runtime.world && ConfigManager::Get().GetBool(CONFIG_SECTION, "apply_on_startup", false))
            for (std::size_t index = 0; index < SETTING_INFO.size(); ++index)
                if (const auto value = ChosenValue(index)) ApplySetting(runtime.world, index, *value);
        // Read before the menu is built, so the list the launcher keeps is right too.
        ReadGameValues(round);
    });
}
