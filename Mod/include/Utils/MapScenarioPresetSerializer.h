#pragma once

#include <array>
#include <string>
#include <string_view>

#include "Menu/Preset.h"
#include "Utils/LoadoutPresetSerializer.h"
#include "Utils/NPCPresetSerializer.h"
#include "Utils/PlayerPresetSerializer.h"

struct MapScenarioPresetData : PresetDataBase {
    static constexpr const char* K_PRESETS_SUBDIR = "presets/scenarios";
    static constexpr const char* K_PRESET_KIND = "map_scenario";

    enum class Gear : std::uint8_t { Full, Brawling, Blossfechten };
    inline static constexpr std::array<const char*, 3> K_GEAR_NAMES{"Full Gear", "Brawling", "Blossfechten"};
    static constexpr PresetFieldCondition K_IN_FREE_MODE{"PreLoad", "freeMode", 1.0, 1.0};
    static constexpr PresetFieldCondition K_IN_CAMPAIGN{"PreLoad", "freeMode", 0.0, 0.0};

    struct PreLoadOptions {
        bool freshStart = false;
        bool tutorial = false;
        bool freeMode = false;
        bool carnage = false;
        int foesAmount = 3;
        int foeTier = 0;
        Gear gear = Gear::Full;
        int combatantsAmount = 3;
        int opponentTier = 0;
    } preLoad{};

    struct AutoSpawnOptions {
        bool enabled = false;
        int npcCount = 0;
        PresetLink<PlayerPresetData> playerPreset;
        PresetLink<LoadoutPresetData> loadoutPreset;
        PresetLink<NPCPresetData> npcPreset;
    } autoSpawn{};

    std::string packageName;

    [[nodiscard]] PresetOperationResult ValidateForSave() const;
    [[nodiscard]] PresetOperationResult ValidateForSave(
        const std::filesystem::path& appDataRoot, PresetResolveContext& context
    ) const;
    static std::array<PresetFieldDescriptor, 11> GetPresetFields(MapScenarioPresetData& data);
    static void SerializeCustom(
        const MapScenarioPresetData& data, CSimpleIniA& ini, std::string_view sectionPrefix = {}
    );
    [[nodiscard]] static PresetOperationResult DeserializeCustom(
        MapScenarioPresetData& data, const CSimpleIniA& ini, std::string_view sectionPrefix = {}
    );
};

using MapScenarioPresetSerializer = PresetSerializer<MapScenarioPresetData>;
