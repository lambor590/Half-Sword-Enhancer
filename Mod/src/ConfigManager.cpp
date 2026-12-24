#include <Windows.h>
#include <ShlObj.h>
#include <KnownFolders.h>

#include <array>
#include <fstream>
#include <string>
#include <string_view>

#include "ConfigManager.h"

namespace {
    void MoveOrMergeEntry(const std::filesystem::path& source, const std::filesystem::path& dest) {
        std::error_code ec;
        if (std::filesystem::is_symlink(source, ec) || ec) return;
        if (const auto parent = dest.parent_path(); !parent.empty()) {
            std::filesystem::create_directories(parent, ec);
            if (ec) return;
        }

        if (!std::filesystem::exists(dest, ec) && !ec) {
            std::filesystem::rename(source, dest, ec);
            if (!ec) return;
            ec.clear();
            if (std::filesystem::is_directory(source, ec) && !ec) {
                std::filesystem::copy(source, dest, std::filesystem::copy_options::recursive, ec);
                if (!ec) std::filesystem::remove_all(source, ec);
            } else {
                std::filesystem::copy_file(source, dest, ec);
                if (!ec) std::filesystem::remove(source, ec);
            }
            return;
        }

        if (std::filesystem::is_directory(source, ec) && !ec && std::filesystem::is_directory(dest, ec) && !ec) {
            for (const auto& child : std::filesystem::directory_iterator(source, ec)) {
                if (ec) break;
                MoveOrMergeEntry(child.path(), dest / child.path().filename());
            }
            std::filesystem::remove(source, ec);
        }
    }

    struct LegacyMapping {
        std::string_view from;
        std::string_view to;
    };

    void MigrateFlatEntries(const std::filesystem::path& sourceRoot, const std::filesystem::path& targetRoot) {
        static constexpr std::array<LegacyMapping, 15> FLAT_MAPPINGS = {{
            {"config.ini", "config/mod.ini"},
            {"imgui.ini", "config/imgui.ini"},
            {"launcher.toml", "config/launcher.toml"},
            {"account.toml", "auth/account.toml"},
            {"config_profiles", "config/profiles"},
            {"weapon_presets", "presets/weapons"},
            {"armor_presets", "presets/armor"},
            {"loadout_presets", "presets/loadouts"},
            {"npc_presets", "presets/npcs"},
            {"player_presets", "presets/players"},
            {"item_spawn_presets", "presets/items"},
            {"map_scenario_presets", "presets/scenarios"},
            {"asset_overrides", "overrides/active"},
            {"override_packs", "overrides/packs"},
            {"save_backups", "backups"},
        }};
        std::error_code ec;
        for (const auto& mapping : FLAT_MAPPINGS) {
            const auto src = sourceRoot / mapping.from;
            if (std::filesystem::exists(src, ec) && !ec) {
                MoveOrMergeEntry(src, targetRoot / mapping.to);
            }
            ec.clear();
        }
    }

    void MigrateLegacyLayout(const std::filesystem::path& target) {
        // Reorganize any flat files already in %LOCALAPPDATA%\Half Sword Enhancer first.
        MigrateFlatEntries(target, target);

        PWSTR roamingPath = nullptr;
        if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roamingPath)) || !roamingPath) return;
        const std::filesystem::path legacy = std::filesystem::path(roamingPath) / "Half Sword Enhancer";
        CoTaskMemFree(roamingPath);

        std::error_code ec;
        if (!std::filesystem::is_directory(legacy, ec) || ec || std::filesystem::is_symlink(legacy, ec) || ec) return;
        if (std::filesystem::equivalent(legacy, target, ec) && !ec) return;

        MigrateFlatEntries(legacy, target);
        const auto legacyDiagnostics = legacy / "diagnostics";
        if (std::filesystem::exists(legacyDiagnostics, ec) && !ec) {
            MoveOrMergeEntry(legacyDiagnostics, target / "diagnostics");
        }
        ec.clear();
        if (std::filesystem::is_empty(legacy, ec) && !ec) {
            std::filesystem::remove(legacy, ec);
        }
    }
} // namespace

const std::filesystem::path& ConfigManager::GetAppDataPath() {
    static const std::filesystem::path CACHED = [] {
        PWSTR appDataPath = nullptr;
        std::filesystem::path result;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &appDataPath))) {
            result = std::filesystem::path(appDataPath) / "Half Sword Enhancer";
            CoTaskMemFree(appDataPath);
            std::filesystem::create_directories(result);
            try {
                MigrateLegacyLayout(result);
            } catch (const std::exception& error) {
                // The log lives in this folder, so it can't be written yet.
                OutputDebugStringA(error.what());
            }
        } else {
            result = std::filesystem::current_path();
        }
        return result;
    }();
    return CACHED;
}

ConfigManager& ConfigManager::Get() {
    static ConfigManager manager;
    return manager;
}

ConfigManager::ConfigManager() : configPath(GetAppDataPath() / "config" / "mod.ini") {
    ini.SetUnicode();
    std::error_code error;
    if (std::filesystem::is_regular_file(configPath, error) && !error) {
        if (ini.LoadFile(configPath.string().c_str()) >= 0) return;
        ini.Reset();
        ini.SetUnicode();
    }
    needsSave = true;
}

bool ConfigManager::WriteConfig(const std::string& content) const noexcept {
    try {
        std::error_code error;
        std::filesystem::create_directories(configPath.parent_path(), error);
        if (error) return false;

        auto temporary = configPath;
        temporary += L".tmp";

        {
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            if (!output) return false;
            output.write(content.data(), static_cast<std::streamsize>(content.size()));
            output.close();
            if (!output) {
                std::filesystem::remove(temporary, error);
                return false;
            }
        }

        if (!MoveFileExW(temporary.c_str(), configPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            std::filesystem::remove(temporary, error);
            return false;
        }

        return true;
    } catch (...) {
        return false;
    }
}

void ConfigManager::MarkChangedLocked() {
    ++revision;
    needsSave.store(true, std::memory_order_relaxed);
}

bool ConfigManager::Flush() noexcept {
    if (!needsSave.load(std::memory_order_relaxed)) return true;
    try {
        const std::lock_guard writerLock(writerMutex);
        std::string content;
        std::uint64_t savedRevision = 0;
        {
            const std::lock_guard lock(mutex);
            if (!needsSave.load(std::memory_order_relaxed)) return true;
            if (batchDepth != 0 || ini.Save(content) < 0) return false;
            savedRevision = revision;
        }
        if (!WriteConfig(content)) return false;
        const std::lock_guard lock(mutex);
        needsSave.store(revision != savedRevision, std::memory_order_relaxed);
        return true;
    } catch (...) {
        return false;
    }
}

void ConfigManager::BeginBatch() {
    const std::lock_guard lock(mutex);
    ++batchDepth;
}

void ConfigManager::EndBatch() {
    const std::lock_guard lock(mutex);
    --batchDepth;
}

int ConfigManager::GetInt(const char* section, const char* key, int defaultValue) {
    const std::lock_guard lock(mutex);
    return ini.GetLongValue(section, key, defaultValue);
}

bool ConfigManager::GetBool(const char* section, const char* key, bool defaultValue) {
    const std::lock_guard lock(mutex);
    return ini.GetBoolValue(section, key, defaultValue);
}

float ConfigManager::GetFloat(const char* section, const char* key, float defaultValue) {
    const std::lock_guard lock(mutex);
    return static_cast<float>(ini.GetDoubleValue(section, key, defaultValue));
}

double ConfigManager::GetDouble(const char* section, const char* key, double defaultValue) {
    const std::lock_guard lock(mutex);
    return ini.GetDoubleValue(section, key, defaultValue);
}

std::string ConfigManager::GetString(const char* section, const char* key, std::string_view defaultValue) {
    const std::lock_guard lock(mutex);
    const char* value = ini.GetValue(section, key, nullptr);
    return value ? std::string(value) : std::string(defaultValue);
}

void ConfigManager::SetInt(const char* section, const char* key, int value) {
    const std::lock_guard lock(mutex);
    if (ini.GetValue(section, key) && ini.GetLongValue(section, key) == value) return;
    ini.SetLongValue(section, key, value);
    MarkChangedLocked();
}

void ConfigManager::SetBool(const char* section, const char* key, bool value) {
    const std::lock_guard lock(mutex);
    if (ini.GetValue(section, key) && ini.GetBoolValue(section, key) == value) return;
    ini.SetBoolValue(section, key, value);
    MarkChangedLocked();
}

void ConfigManager::SetFloat(const char* section, const char* key, float value) {
    const std::lock_guard lock(mutex);
    if (ini.GetValue(section, key) && static_cast<float>(ini.GetDoubleValue(section, key)) == value) return;
    ini.SetDoubleValue(section, key, value);
    MarkChangedLocked();
}

void ConfigManager::SetDouble(const char* section, const char* key, double value) {
    const std::lock_guard lock(mutex);
    if (ini.GetValue(section, key) && ini.GetDoubleValue(section, key) == value) return;
    ini.SetDoubleValue(section, key, value);
    MarkChangedLocked();
}

void ConfigManager::SetString(const char* section, const char* key, const char* value) {
    const std::lock_guard lock(mutex);
    const char* previous = ini.GetValue(section, key);
    if (previous && value && std::string_view(previous) == value) return;
    ini.SetValue(section, key, value);
    MarkChangedLocked();
}

void ConfigManager::DeleteSection(const char* section) {
    const std::lock_guard lock(mutex);
    if (ini.Delete(section, nullptr)) MarkChangedLocked();
}
