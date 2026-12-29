#include "Utils/LauncherPresets.h"

#include <condition_variable>
#include <memory>
#include <mutex>

#include "Hooks/GameHook.h"
#include "Utils/EquipmentApplication.h"
#include "Utils/ItemSpawnPresetSerializer.h"
#include "Utils/LoadoutPresetResolver.h"
#include "Utils/NPCPresetSerializer.h"
#include "Utils/PlayerPresetSerializer.h"
#include "Utils/PresetApplication.h"
#include "Utils/SpawnWorkflow.h"

namespace {
    constexpr auto PATIENCE = std::chrono::milliseconds(1500);
    constexpr const char* NO_PLAYER = "Enter a map first";

    /// What the game thread reports back. It may still report after the wait is over.
    class Outcome {
    public:
        void Finish(std::string why = {}) {
            {
                const std::scoped_lock lock(mutex);
                if (done) return;
                done = true;
                error = std::move(why);
            }
            signal.notify_one();
        }

        [[nodiscard]] std::string Wait() {
            std::unique_lock lock(mutex);
            if (signal.wait_for(lock, PATIENCE, [this] { return done; })) return error;
            done = true;
            return "The game isn't answering";
        }

        [[nodiscard]] bool Awaited() {
            const std::scoped_lock lock(mutex);
            return !done;
        }

    private:
        std::mutex mutex;
        std::condition_variable signal;
        std::string error;
        bool done = false;
    };
    using Report = std::shared_ptr<Outcome>;

    /// Runs `work` with a player on the game thread; `work` settles the report, now or some ticks later.
    template <typename Work> [[nodiscard]] std::string OnGameThread(Work&& work) {
        auto report = std::make_shared<Outcome>();
        const bool queued = GameHook::QueueAction(
            [report, work = std::forward<Work>(work)](const RuntimeContextSnapshot& runtime) mutable {
                // A paused game keeps what it was asked, which must not all run when it resumes.
                if (!report->Awaited()) return;
                if (!runtime.world || !runtime.player) {
                    report->Finish(NO_PLAYER);
                    return;
                }
                try {
                    work(runtime, report);
                } catch (...) {
                    report->Finish("HSE couldn't do that");
                }
            }
        );
        return queued ? report->Wait() : "The game isn't ready";
    }

    [[nodiscard]] SpawnWorkflow::SpawnCompletion Reporting(const Report& report) {
        return [report](const SpawnWorkflow::SpawnResult& result) {
            report->Finish(result.success ? "" : result.error.empty() ? "It could not be added" : result.error);
        };
    }

    [[nodiscard]] EquipmentApplication::LoadoutApplyCallback Equipping(const Report& report) {
        return [report](bool success) { report->Finish(success ? "" : "It could not be equipped"); };
    }

    template <typename Serializer, typename Next>
    [[nodiscard]] std::string WithPreset(const std::string& id, Next&& next) {
        const auto located = Serializer::FindPresetById(id);
        if (!located.success) return located.error;
        auto loaded = Serializer::LoadFromFileResult(located.path);
        if (!loaded.success) return loaded.error;
        return next(std::move(loaded.value));
    }

    [[nodiscard]] std::string SpawnItem(ItemSpawnPresetData item) {
        return OnGameThread([item = std::move(item)](const RuntimeContextSnapshot& runtime, const Report& report) {
            (void)SpawnWorkflow::SpawnItemPreset(runtime, item, Reporting(report));
        });
    }

    [[nodiscard]] std::string EquipWeapon(WeaponPresetData weapon) {
        return OnGameThread([weapon = std::move(weapon)](const RuntimeContextSnapshot& runtime, const Report& report) {
            std::string error;
            const bool equipped = EquipmentApplication::SynchronizeConfiguredWeaponActors(
                runtime.world, runtime.player, 0, &weapon, &error
            );
            report->Finish(equipped ? "" : error.empty() ? "It could not be equipped" : error);
        });
    }

    [[nodiscard]] std::string EquipArmor(ArmorPresetData piece) {
        return OnGameThread([piece = std::move(piece)](const RuntimeContextSnapshot& runtime, const Report& report) {
            const auto slot = static_cast<std::size_t>(piece.passport.Slot_30_7561CB484566A4512003EA96ED44F88D);
            if (slot >= LoadoutPresetData::K_ARMOR_SLOT_COUNT) {
                report->Finish("It does not fit any armor slot");
                return;
            }
            std::vector<ArmorPresetData> armor{piece};
            for (std::size_t index = 0; index < LoadoutPresetData::K_ARMOR_SLOT_COUNT; ++index) {
                ArmorPresetData worn;
                if (index != slot && EquipmentApplication::CaptureEquippedArmorPreset(
                                         runtime.player, static_cast<SDK::EArmorSlots_Enum>(index), worn
                                     ))
                    armor.push_back(std::move(worn));
            }
            std::string error;
            if (!EquipmentApplication::ApplyPlayerArmorSet(
                    runtime.world, runtime.player, armor, &error, Equipping(report)
                ))
                report->Finish(error);
        });
    }

    [[nodiscard]] std::string EquipLoadout(const LoadoutPresetData& loadout) {
        auto resolved = LoadoutPresetResolver{}.Resolve(loadout);
        if (!resolved.success || !resolved.value) return resolved.Diagnostic();
        return OnGameThread(
            [target = std::move(*resolved.value)](const RuntimeContextSnapshot& runtime, const Report& report) {
                std::string error;
                if (!EquipmentApplication::ApplyPlayerLoadout(
                        runtime.world, runtime.player, target, &error, Equipping(report)
                    ))
                    report->Finish(error);
            }
        );
    }

    [[nodiscard]] std::string SpawnNPC(const NPCPresetData& npc) {
        std::optional<ResolvedLoadoutPresetData> loadout;
        if (!IsEmptyPresetLink(npc.loadout)) {
            auto resolved = LoadoutPresetResolver{}.Resolve(npc.loadout);
            if (!resolved.success || !resolved.value) return resolved.Diagnostic();
            loadout = std::move(*resolved.value);
        }
        auto request = SpawnWorkflow::BuildNPCSpawnParams(npc, std::move(loadout));
        if (!request) return request.error();
        const SpawnConfig place{
            .distanceForward = static_cast<float>(npc.spawnDistanceForward),
            .distanceUp = static_cast<float>(npc.spawnDistanceUp),
            .scale = static_cast<float>(npc.spawnScale),
            .snapToGround = npc.snapToGround,
        };
        return OnGameThread(
            [request = std::move(*request), place](const RuntimeContextSnapshot& runtime, const Report& report) mutable {
                request.onComplete = Reporting(report);
                // An NPC takes a couple of seconds to finish dressing; there is no need to wait for that.
                if (SpawnWorkflow::SpawnNPC(runtime, place, request)) report->Finish();
            }
        );
    }

    [[nodiscard]] std::string BecomePlayer(const PlayerPresetData& player) {
        return OnGameThread(
            [overrides = player.overrides](const RuntimeContextSnapshot& runtime, const Report& report) {
                const bool applied = PresetApplication::ApplyPlayerOverridesAndRefreshBody(runtime.player, overrides);
                report->Finish(applied ? "" : "It could not be applied");
            }
        );
    }
}

std::string LauncherPresets::Apply(const std::string& kind, const std::string& id, Use use) {
    if (kind == WeaponPresetData::K_PRESET_KIND)
        return WithPreset<WeaponPresetSerializer>(id, [use](WeaponPresetData weapon) {
            if (use == Use::Equip) return EquipWeapon(std::move(weapon));
            ItemSpawnPresetData item;
            item.source = ItemSpawnPresetSource::WeaponPreset;
            item.weaponPreset = MakePresetCopyLink(std::move(weapon));
            return SpawnItem(std::move(item));
        });
    if (kind == ArmorPresetData::K_PRESET_KIND)
        return WithPreset<ArmorPresetSerializer>(id, [use](ArmorPresetData armor) {
            if (use == Use::Equip) return EquipArmor(std::move(armor));
            ItemSpawnPresetData item;
            item.source = ItemSpawnPresetSource::ArmorPreset;
            item.armorPreset = MakePresetCopyLink(std::move(armor));
            return SpawnItem(std::move(item));
        });
    if (kind == LoadoutPresetData::K_PRESET_KIND) return WithPreset<LoadoutPresetSerializer>(id, EquipLoadout);
    if (kind == NPCPresetData::K_PRESET_KIND) return WithPreset<NPCPresetSerializer>(id, SpawnNPC);
    if (kind == PlayerPresetData::K_PRESET_KIND) return WithPreset<PlayerPresetSerializer>(id, BecomePlayer);
    if (kind == ItemSpawnPresetData::K_PRESET_KIND) return WithPreset<ItemSpawnPresetSerializer>(id, SpawnItem);
    return "This preset can't be used from here";
}
