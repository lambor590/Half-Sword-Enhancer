#include "Utils/LauncherPresets.h"

#include <array>
#include <format>
#include <span>
#include <string_view>
#include <utility>

#include "Utils/ItemSpawnPresetSerializer.h"
#include "Utils/JsonText.h"
#include "Utils/LoadoutPresetSerializer.h"
#include "Utils/MapScenarioPresetSerializer.h"
#include "Utils/NPCPresetSerializer.h"
#include "Utils/PlayerPresetSerializer.h"

namespace {
    using JsonText::Quote;

    /// Those that are not here go by their own name.
    constexpr std::array<std::pair<std::string_view, std::string_view>, 5> GROUPS{{
        {"Overrides", "Stats"},
        {"Physical", "Body"},
        {"Physics", "Strength & Stability"},
        {"BodyCondition", "Limb Health"},
        {"State", "Condition"},
    }};

    [[nodiscard]] std::string_view GroupOf(std::string_view section) {
        for (const auto& [from, to] : GROUPS)
            if (from == section) return to;
        return section;
    }

    /// "protectionBlunt" reads "Protection Blunt".
    [[nodiscard]] std::string NameOf(std::string_view key) {
        std::string name;
        for (const char letter : key) {
            const bool upper = letter >= 'A' && letter <= 'Z';
            if (upper && !name.empty() && name.back() >= 'a' && name.back() <= 'z') name += ' ';
            name += name.empty() && letter >= 'a' && letter <= 'z' ? static_cast<char>(letter - 'a' + 'A') : letter;
        }
        return name;
    }

    struct Row {
        std::string_view section;
        std::string_view id;
        std::string_view group;
        std::string_view name;
        std::string_view tip;
        std::string_view type;
        /// The kind of preset it takes.
        std::string_view to;
        /// It may be left as the game has it, or empty if it takes a preset.
        bool loose = false;
        double value = 0.0;
        double least = 0.0;
        double most = 0.0;
        std::span<const char* const> choices{};
        PresetFieldCondition when{};
    };

    [[nodiscard]] double Read(const PresetFieldDescriptor& field) {
        switch (field.type) {
            case PresetFieldType::Int: return *static_cast<const int*>(field.value);
            case PresetFieldType::Double: return *static_cast<const double*>(field.value);
            case PresetFieldType::Bool: return *static_cast<const bool*>(field.value) ? 1.0 : 0.0;
            case PresetFieldType::String:
            case PresetFieldType::Vec3:
            case PresetFieldType::Rotator:
            case PresetFieldType::Color: break;
        }
        return 0.0;
    }

    class Catalog {
    public:
        explicit Catalog(std::string_view kind) : kind(kind) {}

        void Add(const Row& row) {
            if (!text.empty()) text += ',';
            text += std::format(
                R"({{"kind":"{}","section":{},"id":{},"group":{},"name":{},"tip":{},"type":"{}","to":"{}","loose":{},"value":{:.6g},"min":{:.6g},"max":{:.6g},"when":{{"section":{},"id":{},"min":{:.6g},"max":{:.6g}}},"choices":[)",
                kind, Quote(row.section), Quote(row.id), Quote(row.group), Quote(row.name), Quote(row.tip), row.type,
                row.to, row.loose, row.value, row.least, row.most, Quote(row.when.section ? row.when.section : ""),
                Quote(row.when.key ? row.when.key : ""), row.when.least, row.when.most
            );
            for (std::size_t index = 0; index < row.choices.size(); ++index)
                text +=
                    std::format(R"({}{{"name":{},"value":{}}})", index ? "," : "", Quote(row.choices[index]), index);
            text += "]}";
        }

        void Add(std::span<const PresetFieldDescriptor> fields) {
            for (const auto& field : fields) {
                if (!field.name) continue;
                Add({
                    .section = field.section,
                    .id = field.key,
                    .group = field.group,
                    .name = field.name,
                    .type = field.type == PresetFieldType::Bool     ? "bool"
                            : field.type == PresetFieldType::Double ? "float"
                                                                    : "int",
                    .value = Read(field),
                    .least = field.least,
                    .most = field.most,
                    .choices = field.choices,
                    .when = field.when,
                });
            }
        }

        void Add(std::span<const PresetOverrideDescriptor> fields) {
            for (const auto& [section, field] : fields) {
                const std::string name = NameOf(field.name);
                Add({
                    .section = section,
                    .id = field.name,
                    .group = GroupOf(section),
                    .name = name,
                    .tip = field.tooltip ? field.tooltip : "",
                    .type = field.type == OverrideFieldType::Bool  ? "bool"
                            : field.type == OverrideFieldType::Int ? "int"
                                                                   : "float",
                    .loose = true,
                });
            }
        }

        void AddLink(
            std::string_view section, std::string_view group, std::string_view name, std::string_view to,
            bool loose = true, const PresetFieldCondition& when = {}
        ) {
            Add({
                .section = section,
                .id = "preset_id",
                .group = group,
                .name = name,
                .type = "link",
                .to = to,
                .loose = loose,
                .when = when,
            });
        }

        [[nodiscard]] std::string Take() { return std::move(text); }

    private:
        std::string_view kind;
        std::string text;
    };

    [[nodiscard]] std::string OfWeapon() {
        Catalog all(WeaponPresetData::K_PRESET_KIND);
        WeaponPresetData weapon;
        all.Add(WeaponPresetData::GetPresetOverrides(weapon));
        all.Add(WeaponPresetData::GetPresetFields(weapon));
        return all.Take();
    }

    [[nodiscard]] std::string OfArmor() {
        Catalog all(ArmorPresetData::K_PRESET_KIND);
        ArmorPresetData armor;
        all.Add(ArmorPresetData::GetPresetOverrides(armor));
        all.Add(ArmorPresetData::GetPresetFields(armor));
        return all.Take();
    }

    [[nodiscard]] std::string OfLoadout() {
        Catalog all(LoadoutPresetData::K_PRESET_KIND);
        for (std::size_t index = 0; index < LoadoutPresetData::K_WEAPON_SLOT_COUNT; ++index)
            all.AddLink(
                "Weapon." + std::string(LoadoutPresetData::K_WEAPON_SLOT_KEYS[index]), "Weapons",
                LoadoutPresetData::K_WEAPON_SLOT_LABELS[index], WeaponPresetData::K_PRESET_KIND
            );
        for (std::size_t index = 0; index < LoadoutPresetData::K_ARMOR_SLOT_COUNT; ++index) {
            const auto key = LoadoutPresetData::K_ARMOR_SLOT_KEYS[index];
            // The game puts nothing there.
            if (key.starts_with("Reserved")) continue;
            all.AddLink(
                "Armor." + std::string(key), "Armor", LoadoutPresetData::K_ARMOR_SLOT_LABELS[index],
                ArmorPresetData::K_PRESET_KIND
            );
        }
        return all.Take();
    }

    [[nodiscard]] std::string OfNPC() {
        Catalog all(NPCPresetData::K_PRESET_KIND);
        NPCPresetData npc;
        all.Add(NPCPresetData::GetPresetFields(npc));
        all.AddLink("Links.Loadout", "Fighter", "Equipment", LoadoutPresetData::K_PRESET_KIND);
        all.Add(NPCPresetData::GetPresetOverrides(npc));
        return all.Take();
    }

    [[nodiscard]] std::string OfPlayer() {
        Catalog all(PlayerPresetData::K_PRESET_KIND);
        PlayerPresetData player;
        all.Add(PlayerPresetData::GetPresetOverrides(player));
        return all.Take();
    }

    [[nodiscard]] std::string OfItem() {
        const auto from = [](ItemSpawnPresetSource source) {
            const auto value = static_cast<double>(source);
            return PresetFieldCondition{"Item", "source", value, value};
        };
        Catalog all(ItemSpawnPresetData::K_PRESET_KIND);
        ItemSpawnPresetData item;
        all.AddLink(
            "Links.Weapon", "Item", "Weapon Preset", WeaponPresetData::K_PRESET_KIND, false,
            from(ItemSpawnPresetSource::WeaponPreset)
        );
        all.AddLink(
            "Links.Armor", "Item", "Armor Preset", ArmorPresetData::K_PRESET_KIND, false,
            from(ItemSpawnPresetSource::ArmorPreset)
        );
        all.Add(ItemSpawnPresetData::GetPresetFields(item));
        return all.Take();
    }

    [[nodiscard]] std::string OfScenario() {
        Catalog all(MapScenarioPresetData::K_PRESET_KIND);
        MapScenarioPresetData fight;
        all.Add(MapScenarioPresetData::GetPresetFields(fight));
        all.Add({
            .section = "PreLoad",
            .id = "gear",
            .name = "Gear",
            .type = "int",
            .choices = MapScenarioPresetData::K_GEAR_NAMES,
            .when = MapScenarioPresetData::K_IN_FREE_MODE,
        });
        all.AddLink("Links.Player", "", "Your Body", PlayerPresetData::K_PRESET_KIND);
        all.AddLink("Links.Loadout", "", "Your Equipment", LoadoutPresetData::K_PRESET_KIND);
        all.AddLink("Links.NPC", "", "Extra NPCs", NPCPresetData::K_PRESET_KIND);
        return all.Take();
    }
}

std::string LauncherPresets::Describe() {
    return std::format(
        "{{\"ok\":true,\"result\":{{\"values\":[{},{},{},{},{},{},{}]}}}}\n", OfWeapon(), OfArmor(), OfLoadout(),
        OfNPC(), OfPlayer(), OfItem(), OfScenario()
    );
}
