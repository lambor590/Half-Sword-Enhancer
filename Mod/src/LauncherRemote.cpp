#include "Utils/LauncherRemote.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <format>
#include <fstream>
#include <mutex>
#include <string_view>
#include <vector>

#include "ConfigManager.h"
#include "KeybindManager.h"
#include "Logger.h"
#include "Menu/Keybind.h"
#include "Menu/MenuManager.h"
#include "Menu/SectionOption.h"
#include "Menu/Sections/World/MapLoaderSection.h"
#include "NotificationManager.h"
#include "Utils/JsonText.h"
#include "Utils/LauncherPresets.h"
#include "Utils/MapRegistry.h"
#include "Utils/MapScenarioPresetSerializer.h"
#include "SDK/Engine_classes.hpp"

namespace {
    using JsonText::Field;
    using JsonText::Quote;

    constexpr auto PATIENCE = std::chrono::milliseconds(1500);
    constexpr std::string_view KEYS = "Keybinds";
    constexpr std::string_view MENU_KEY = "toggle_gui_key";
    constexpr std::string_view UNBIND_KEY = "unbind_key";

    enum class Stage : std::uint8_t { Free, Asked, Answered };

    Logger logger{"LauncherRemote"};
    std::mutex exchange;
    std::condition_variable answered;
    std::string request;
    std::string reply;
    Stage stage = Stage::Free;
    bool closed = false;
    std::atomic<bool> waiting{false};

    [[nodiscard]] std::string Refuse(std::string_view why) {
        return "{\"ok\":false,\"error\":" + Quote(why) + "}\n";
    }

    [[nodiscard]] std::string Done() { return "{\"ok\":true,\"result\":{}}\n"; }

    [[nodiscard]] const char* Flag(bool value) { return value ? "true" : "false"; }

    [[nodiscard]] double Read(const KeybindParam& param) {
        switch (param.type) {
            case KeybindParam::Type::Int: return *static_cast<const int*>(param.valuePtr);
            case KeybindParam::Type::Float: return *static_cast<const float*>(param.valuePtr);
            case KeybindParam::Type::Double: return *static_cast<const double*>(param.valuePtr);
            case KeybindParam::Type::Bool: return *static_cast<const bool*>(param.valuePtr) ? 1.0 : 0.0;
        }
        return 0.0;
    }

    void Write(const KeybindParam& param, double value) {
        // Equal limits mean none, as in the menu.
        if (param.type != KeybindParam::Type::Bool && param.minValue < param.maxValue)
            value = std::clamp(value, static_cast<double>(param.minValue), static_cast<double>(param.maxValue));
        switch (param.type) {
            case KeybindParam::Type::Int: *static_cast<int*>(param.valuePtr) = static_cast<int>(value); break;
            case KeybindParam::Type::Float: *static_cast<float*>(param.valuePtr) = static_cast<float>(value); break;
            case KeybindParam::Type::Double: *static_cast<double*>(param.valuePtr) = value; break;
            case KeybindParam::Type::Bool: *static_cast<bool*>(param.valuePtr) = value != 0.0; break;
        }
    }

    [[nodiscard]] std::string Describe(
        const KeybindParam& param, std::string_view section, std::span<const OptionChoice> choices
    ) {
        const char* type = param.type == KeybindParam::Type::Bool  ? "bool"
                           : param.type == KeybindParam::Type::Int ? "int"
                                                                   : "float";
        std::string out = std::format(
            R"({{"section":{},"id":{},"name":{},"tip":{},"type":"{}","value":{:.6g},"min":{:.6g},"max":{:.6g},"choices":[)",
            Quote(section), Quote(param.name), Quote(param.displayName), Quote(param.tooltip ? param.tooltip : ""),
            type, Read(param), param.minValue, param.maxValue
        );
        for (const auto& choice : choices) {
            if (&choice != choices.data()) out += ',';
            out += std::format(R"({{"name":{},"value":{:.6g}}})", Quote(choice.name), choice.value);
        }
        return out + "]}";
    }

    struct Row {
        std::string_view tab;
        std::string_view section;
        std::string_view group;
        std::string_view id;
        std::string_view name;
        std::string_view tip;
        std::string_view kind;
        std::string_view why;
        std::string_view keyField = "key";
        int key = 0;
        bool on = false;
        bool kept = false;
        bool ready = true;
        bool danger = false;
    };

    class Catalog {
    public:
        void Begin(const Row& row) {
            if (!text.empty()) text += ',';
            text += std::format(
                R"({{"tab":{},"section":{},"group":{},"id":{},"name":{},"tip":{},"kind":"{}","why":{},"key_field":"{}","key":{},"on":{},"kept":{},"ready":{},"danger":{},"params":[)",
                Quote(row.tab), Quote(row.section), Quote(row.group), Quote(row.id), Quote(row.name), Quote(row.tip),
                row.kind, Quote(row.why), row.keyField, row.key, Flag(row.on), Flag(row.kept), Flag(row.ready),
                Flag(row.danger)
            );
            firstParam = true;
        }

        void Add(const KeybindParam& param, std::string_view section, std::span<const OptionChoice> choices = {}) {
            if (!std::exchange(firstParam, false)) text += ',';
            text += Describe(param, section, choices);
        }

        void End() { text += "]}"; }

        [[nodiscard]] std::string Finish() { return "{\"ok\":true,\"result\":{\"features\":[" + text + "]}}\n"; }

    private:
        std::string text;
        bool firstParam = true;
    };

    void AddOptions(Catalog& catalog, const char* tab, Section& section) {
        const auto options = section.GetOptions();
        for (std::size_t index = 0; index < options.size();) {
            const std::string_view group = options[index].group;
            catalog.Begin(
                {.tab = tab, .section = section.GetName(), .group = group, .name = group, .kind = "options", .kept = true}
            );
            for (; index < options.size() && options[index].group == group; ++index)
                catalog.Add(options[index].param, options[index].configSection, options[index].choices);
            catalog.End();
        }
    }

    void AddMenuKeys(Catalog& catalog, const char* tab, const Section& section) {
        const Row row{.tab = tab, .section = section.GetName(), .group = "Shortcuts", .id = KEYS, .kind = "key", .kept = true};
        Row menu = row;
        menu.name = "Open / Close Menu";
        menu.keyField = MENU_KEY;
        menu.key = KeybindManager::GetToggleGuiKey();
        catalog.Begin(menu);
        catalog.End();
        Row unbind = row;
        unbind.name = "Clear Shortcut";
        unbind.tip = "Press while assigning in the HSE menu to clear a shortcut";
        unbind.keyField = UNBIND_KEY;
        unbind.key = KeybindManager::GetUnbindKey();
        catalog.Begin(unbind);
        catalog.End();
    }

    [[nodiscard]] std::string Features() {
        Catalog catalog;
        MenuManager::Get().ForEachSection([&catalog](const char* tab, Section& section) {
            if (auto* keybinds = section.GetSearchKeybinds()) {
                for (const auto& entry : keybinds->Entries()) {
                    catalog.Begin({
                        .tab = tab,
                        .section = section.GetName(),
                        .group = entry.group,
                        .id = entry.configSection,
                        .name = entry.name,
                        .tip = entry.tooltip,
                        .kind = entry.IsState() ? "state" : "command",
                        .key = *entry.keyPtr,
                        .on = entry.IsState() && entry.CurrentState(),
                        .kept = !entry.IsState() || !entry.stateGetter,
                        .ready = entry.IsAvailable(),
                        .danger = entry.destructive,
                    });
                    for (const auto& param : entry.params)
                        catalog.Add(param, entry.configSection);
                    catalog.End();
                }
            }
            if (section.HasMenuKeys()) AddMenuKeys(catalog, tab, section);
            AddOptions(catalog, tab, section);
        });
        return catalog.Finish();
    }

    void Keep(const char* name, const std::string& text) {
        const auto directory = ConfigManager::GetAppDataPath() / "cache";
        const auto path = directory / name;
        auto unfinished = path;
        unfinished += ".tmp";
        std::error_code error;
        std::filesystem::create_directories(directory, error);
        {
            std::ofstream file(unfinished, std::ios::binary | std::ios::trunc);
            file << text;
            if (!file.flush()) {
                logger.Log("%s not saved", name);
                return;
            }
        }
        std::filesystem::rename(unfinished, path, error);
        if (error) logger.Log("%s not saved: %s", name, error.message().c_str());
    }

    [[nodiscard]] KeybindEntry* FindEntry(std::string_view id) {
        KeybindEntry* found = nullptr;
        MenuManager::Get().ForEachSection([&](const char*, Section& section) {
            auto* keybinds = found ? nullptr : section.GetSearchKeybinds();
            if (!keybinds) return;
            const auto entry = std::ranges::find(keybinds->Entries(), id, &KeybindEntry::configSection);
            if (entry != keybinds->Entries().end()) found = &*entry;
        });
        return found;
    }

    [[nodiscard]] const SectionOption* FindOption(std::string_view id, std::string_view field) {
        const SectionOption* found = nullptr;
        MenuManager::Get().ForEachSection([&](const char*, Section& section) {
            for (const auto& option : section.GetOptions())
                if (id == option.configSection && field == option.param.name) found = &option;
        });
        return found;
    }

    [[nodiscard]] std::string SetMenuKey(std::string_view field, int key) {
        if (!KeybindManager::IsValidKey(key)) return Refuse("Menu shortcuts cannot be removed");
        if (field == MENU_KEY)
            KeybindManager::SetToggleGuiKey(key);
        else if (field == UNBIND_KEY)
            KeybindManager::SetUnbindKey(key);
        else
            return Refuse("Unknown option");
        KeybindManager::SaveKeybinds();
        return Done();
    }

    [[nodiscard]] std::string SetField(KeybindEntry& entry, std::string_view field, double value) {
        if (field == "enabled") {
            if (!entry.IsState()) return Refuse("Unknown option");
            if (!entry.IsAvailable()) return Refuse("Not available right now");
            if (entry.CurrentState() != (value != 0.0)) entry.Invoke();
            return Done();
        }
        if (field == "key") {
            const int key = static_cast<int>(value);
            if (key == KeybindManager::GetToggleGuiKey()) return Refuse("That key opens the HSE menu");
            entry.SetKey(KeybindManager::IsValidKey(key) ? key : 0);
            return Done();
        }
        const auto param =
            std::ranges::find_if(entry.params, [field](const KeybindParam& candidate) { return field == candidate.name; });
        if (param == entry.params.end()) return Refuse("Unknown option");
        Write(*param, value);
        entry.CommitParams();
        return Done();
    }

    [[nodiscard]] std::string Set(const std::string& line) {
        const std::string id = Field(line, "id");
        const std::string field = Field(line, "field");
        const std::string text = Field(line, "value");
        double value = 0.0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !std::isfinite(value)) return Refuse("Not a number");

        if (id == KEYS) return SetMenuKey(field, static_cast<int>(value));
        if (const auto* option = FindOption(id, field)) {
            Write(option->param, value);
            option->onChanged();
            return Done();
        }
        auto* entry = FindEntry(id);
        return entry ? SetField(*entry, field, value) : Refuse("Unknown feature");
    }

    [[nodiscard]] std::string Run(const std::string& line) {
        auto* entry = FindEntry(Field(line, "id"));
        if (!entry || entry->IsState()) return Refuse("Unknown feature");
        if (!entry->IsAvailable()) return Refuse("Not available right now");
        entry->Invoke(true);
        return Done();
    }

    [[nodiscard]] std::string Maps(const std::string&) {
        auto& registry = MapRegistry::Get();
        const auto state = registry.GetState();
        if (state == ScanState::NotStarted) registry.RequestScan();
        if (state == ScanState::Failed) return Refuse("No maps found");
        std::string maps;
        if (state == ScanState::Complete)
            for (const auto& map : registry.GetMaps()) {
                if (!maps.empty()) maps += ',';
                maps += std::format(
                    R"({{"name":{},"package":{},"group":{}}})", Quote(map.displayName), Quote(map.packageName),
                    Quote(map.category)
                );
            }
        return std::format("{{\"ok\":true,\"result\":{{\"ready\":{},\"maps\":[{}]}}}}\n", Flag(state == ScanState::Complete), maps);
    }

    [[nodiscard]] std::string Start(const std::string& line) {
        auto scenario = MapScenarioPresetSerializer::DeserializeFromIniResult(Field(line, "ini"));
        if (!scenario.success) return Refuse(scenario.error);
        const auto problem = MapLoaderSection::Start(std::move(scenario.value));
        return problem.empty() ? Done() : Refuse(problem);
    }

    std::optional<MapScenarioPresetData> expected;
    std::chrono::steady_clock::time_point nextLook;

    /// The game shows its splash screens first; travelling before its menu is up would be undone by it.
    void StartExpected() {
        static std::atomic<bool> menuOpen{false};
        if (menuOpen.load(std::memory_order_acquire)) {
            const auto problem = MapLoaderSection::Start(std::move(*expected));
            expected.reset();
            if (!problem.empty()) NotificationManager::NotifyAction("Couldn't start the fight: " + problem, 4.0f);
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now < nextLook) return;
        nextLook = now + std::chrono::milliseconds(250);
        (void)GameHook::QueueAction([](const RuntimeContextSnapshot& runtime) {
            if (runtime.world && runtime.controller && !runtime.world->GetName().contains("SplashScreens"))
                menuOpen.store(true, std::memory_order_release);
        });
    }

    using Handler = std::string (*)(const std::string&);
    struct Method {
        std::string_view name;
        Handler handle;
    };
    constexpr Method METHODS[] = {
        {"features", [](const std::string&) { return Features(); }},
        {"maps", Maps},
        {"start", Start},
        {"set", Set},
        {"run", Run},
    };
}

std::optional<std::string> LauncherRemote::Answer(const std::string& line) {
    const std::string method = Field(line, "method");
    if (std::ranges::find(METHODS, method, &Method::name) == std::end(METHODS)) return std::nullopt;

    std::unique_lock lock(exchange);
    if (closed) return Refuse("HSE is closing");
    request = line;
    stage = Stage::Asked;
    waiting.store(true, std::memory_order_release);
    (void)answered.wait_for(lock, PATIENCE, [] { return stage == Stage::Answered || closed; });
    const bool heard = stage == Stage::Answered;
    // An unanswered request must not run once the launcher has given up on it.
    stage = Stage::Free;
    waiting.store(false, std::memory_order_release);
    return heard ? std::exchange(reply, {}) : Refuse("The game isn't drawing");
}

void LauncherRemote::Pump() {
    if (expected) [[unlikely]]
        StartExpected();
    if (!waiting.load(std::memory_order_acquire)) [[likely]]
        return;
    const std::scoped_lock lock(exchange);
    if (stage != Stage::Asked) return;
    try {
        reply = std::ranges::find(METHODS, Field(request, "method"), &Method::name)->handle(request);
    } catch (...) {
        logger.Log("Launcher request failed");
        reply = Refuse("HSE couldn't do that");
    }
    stage = Stage::Answered;
    answered.notify_one();
}

void LauncherRemote::SaveCatalog() {
    Keep("features.json", Features());
    Keep("presets.json", LauncherPresets::Describe());
}

void LauncherRemote::ExpectFight() {
    const auto path = ConfigManager::GetAppDataPath() / "cache" / "next-fight.ini";
    std::error_code error;
    const auto left = std::filesystem::last_write_time(path, error);
    if (error) return;
    std::string ini;
    {
        std::ifstream file(path, std::ios::binary);
        ini.assign(std::istreambuf_iterator<char>(file), {});
    }
    std::filesystem::remove(path, error);
    // One the game never came to must not surprise the player another day.
    if (std::filesystem::file_time_type::clock::now() - left > std::chrono::minutes(10)) return;
    auto scenario = MapScenarioPresetSerializer::DeserializeFromIniResult(ini);
    if (scenario.success)
        expected = std::move(scenario.value);
    else
        logger.Log("The launcher's fight cannot be read: %s", scenario.error.c_str());
}

void LauncherRemote::Open() noexcept {
    const std::scoped_lock lock(exchange);
    closed = false;
}

void LauncherRemote::Close() noexcept {
    {
        const std::scoped_lock lock(exchange);
        closed = true;
    }
    answered.notify_all();
}
