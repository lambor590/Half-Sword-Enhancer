#include "Utils/LauncherIpcBridge.h"

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "Hooks/GameHook.h"
#include "Logger.h"
#include "Menu/Preset.h"
#include "NotificationManager.h"
#include "SDK/Engine_classes.hpp"
#include "Utils/AssetOverrideManager.h"
#include "Utils/DiscordPresence.h"
#include "Utils/GameBuildInfo.h"
#include "Utils/JsonText.h"
#include "Utils/LauncherPresets.h"
#include "Utils/LauncherRemote.h"

namespace {
    constexpr wchar_t PIPE_NAME[] = L"\\\\.\\pipe\\HalfSwordEnhancer.LiveIpc.v1";
    constexpr DWORD PIPE_BUFFER_SIZE = 65536;
    constexpr std::size_t MAX_REQUEST_BYTES = 65536;

    Logger g_ipcLogger{"LauncherIpcBridge"};
    std::atomic<bool> g_running{false};
    HANDLE g_stopEvent = nullptr;
    // Never destroyed: it still runs when the game closes, and destroying a running std::thread ends in a crash.
    std::thread& g_serverThread = *new std::thread;

    struct Status {
        std::string map;
        DiscordPresence::Session session;
        bool playing = false;
    };

    [[nodiscard]] Status QueryStatus() {
        // The wait can end before the game thread gets there, so it writes to its own copy.
        auto status = std::make_shared<Status>();
        const bool answered = GameHook::Get().ExecuteOnGameThreadAndWait(
            [status](const RuntimeContextSnapshot& runtime) {
                if (runtime.world == nullptr) return;
                status->map = runtime.world->GetName();
                status->session = DiscordPresence::Observe(runtime);
                status->playing = runtime.player != nullptr;
            },
            std::chrono::seconds(1)
        );
        return answered ? *status : Status{};
    }

    [[nodiscard]] unsigned long long MinutesOpen() {
        FILETIME started{}, ended{}, kernel{}, user{}, now{};
        if (!GetProcessTimes(GetCurrentProcess(), &started, &ended, &kernel, &user)) return 0;
        GetSystemTimeAsFileTime(&now);
        const auto ticks = [](const FILETIME& time) {
            return (static_cast<unsigned long long>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
        };
        constexpr unsigned long long MINUTE = 600'000'000;
        return ticks(now) > ticks(started) ? (ticks(now) - ticks(started)) / MINUTE : 0;
    }

    [[nodiscard]] std::string HandleRequest(std::string_view line) {
        const std::string method = JsonText::Field(line, "method");
        if (method == "ping") {
            const auto stats = AssetOverrideManager::Get().GetStats();
            const auto status = QueryStatus();
            const std::string build = GameBuildInfo::Get().buildVersion;
            return "{\"ok\":true,\"result\":{\"pid\":" + std::to_string(GetCurrentProcessId()) +
                   ",\"map\":" + JsonText::Quote(status.map) +
                   ",\"map_title\":" + JsonText::Quote(status.session.map) +
                   ",\"mode\":" + JsonText::Quote(status.session.mode) +
                   ",\"enemies\":" + std::to_string(status.session.enemies) +
                   ",\"minutes\":" + std::to_string(MinutesOpen()) +
                   ",\"playing\":" + (status.playing ? "true" : "false") +
                   ",\"game_build\":" + JsonText::Quote(build) +
                   ",\"overrides_files\":" + std::to_string(stats.files) +
                   ",\"overrides_loaded\":" + std::to_string(stats.loaded) +
                   ",\"overrides_applied\":" + std::to_string(stats.appliedMaterials) + "}}\n";
        }

        if (method == "reload_overrides") {
            AssetOverrideManager::Get().RequestRefresh();
            NotificationManager::NotifyAction("Texture overrides reloaded from Launcher", 2.5f);
            return "{\"ok\":true,\"result\":{\"message\":\"Asset overrides refresh queued\"}}\n";
        }

        if (method == "notify_preset_imported") {
            const std::string name = JsonText::Field(line, "name");
            const std::string kind = JsonText::Field(line, "kind");
            BumpPresetCatalogRevision();
            const std::string label = name.empty()
                                          ? "Preset imported from Launcher"
                                          : ("Imported " + (kind.empty() ? "preset" : kind) + ": " + name);
            NotificationManager::NotifyAction(label, 3.0f);
            return "{\"ok\":true,\"result\":{\"message\":\"Preset catalog refreshed\"}}\n";
        }

        if (method == "use_preset") {
            const auto use = JsonText::Field(line, "how") == "spawn" ? LauncherPresets::Use::Spawn
                                                                      : LauncherPresets::Use::Equip;
            const std::string error =
                LauncherPresets::Apply(JsonText::Field(line, "kind"), JsonText::Field(line, "id"), use);
            if (error.empty()) return "{\"ok\":true,\"result\":{}}\n";
            return "{\"ok\":false,\"error\":" + JsonText::Quote(error) + "}\n";
        }

        if (method == "notify") {
            const std::string msg = JsonText::Field(line, "message");
            if (!msg.empty()) NotificationManager::NotifyAction(msg, 2.5f);
            return "{\"ok\":true,\"result\":{\"message\":\"Notification queued\"}}\n";
        }

        if (auto answer = LauncherRemote::Answer(std::string(line))) return std::move(*answer);

        return "{\"ok\":false,\"error\":\"Unknown IPC method\"}\n";
    }

    bool ReadLineOverlapped(HANDLE pipe, HANDLE ioEvent, std::string& outLine) {
        outLine.clear();
        std::vector<char> chunk(4096);
        while (outLine.size() < MAX_REQUEST_BYTES) {
            OVERLAPPED ov{};
            ov.hEvent = ioEvent;
            ResetEvent(ioEvent);

            DWORD bytesRead = 0;
            const BOOL ok = ReadFile(pipe, chunk.data(), static_cast<DWORD>(chunk.size()), &bytesRead, &ov);
            if (!ok) {
                const DWORD err = GetLastError();
                if (err != ERROR_IO_PENDING) return false;
                HANDLE waits[2] = {ioEvent, g_stopEvent};
                const DWORD waited = WaitForMultipleObjects(2, waits, FALSE, 2000);
                if (waited != WAIT_OBJECT_0) {
                    CancelIo(pipe);
                    return false;
                }
                if (!GetOverlappedResult(pipe, &ov, &bytesRead, FALSE)) return false;
            }
            if (bytesRead == 0) return false;
            outLine.append(chunk.data(), bytesRead);
            if (const auto nl = outLine.find('\n'); nl != std::string::npos) {
                outLine.resize(nl);
                return true;
            }
        }
        return false;
    }

    void WriteAllOverlapped(HANDLE pipe, HANDLE ioEvent, std::string_view payload) {
        OVERLAPPED ov{};
        ov.hEvent = ioEvent;
        ResetEvent(ioEvent);

        DWORD written = 0;
        const BOOL ok = WriteFile(pipe, payload.data(), static_cast<DWORD>(payload.size()), &written, &ov);
        if (!ok && GetLastError() == ERROR_IO_PENDING) {
            HANDLE waits[2] = {ioEvent, g_stopEvent};
            if (WaitForMultipleObjects(2, waits, FALSE, 2000) == WAIT_OBJECT_0) {
                (void)GetOverlappedResult(pipe, &ov, &written, FALSE);
            } else {
                CancelIo(pipe);
            }
        }
    }

    void ServerLoop() noexcept {
        HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (ioEvent == nullptr) return;

        while (g_running.load(std::memory_order_acquire)) {
            HANDLE pipe = CreateNamedPipeW(
                PIPE_NAME,
                PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                4,
                PIPE_BUFFER_SIZE,
                PIPE_BUFFER_SIZE,
                0,
                nullptr
            );
            if (pipe == INVALID_HANDLE_VALUE) {
                WaitForSingleObject(g_stopEvent, 500);
                continue;
            }

            OVERLAPPED ov{};
            ov.hEvent = ioEvent;
            ResetEvent(ioEvent);
            bool connected = ConnectNamedPipe(pipe, &ov) != FALSE;
            if (!connected) {
                const DWORD err = GetLastError();
                if (err == ERROR_PIPE_CONNECTED) {
                    connected = true;
                } else if (err == ERROR_IO_PENDING) {
                    HANDLE waits[2] = {ioEvent, g_stopEvent};
                    const DWORD waited = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                    if (waited == WAIT_OBJECT_0) {
                        DWORD unused = 0;
                        connected = GetOverlappedResult(pipe, &ov, &unused, FALSE) != FALSE;
                    } else {
                        CancelIo(pipe);
                    }
                }
            }

            if (connected && g_running.load(std::memory_order_acquire)) {
                try {
                    std::string request;
                    if (ReadLineOverlapped(pipe, ioEvent, request)) {
                        const std::string response = HandleRequest(request);
                        WriteAllOverlapped(pipe, ioEvent, response);
                        FlushFileBuffers(pipe);
                    }
                } catch (...) {
                    g_ipcLogger.Log("Launcher IPC request handling failed");
                }
                DisconnectNamedPipe(pipe);
            }
            CloseHandle(pipe);
        }

        CloseHandle(ioEvent);
    }
} // namespace

namespace LauncherIpcBridge {
    void Start() noexcept {
        if (g_running.exchange(true, std::memory_order_acq_rel)) return;
        g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (g_stopEvent == nullptr) {
            g_running.store(false, std::memory_order_release);
            return;
        }
        LauncherRemote::Open();
        try {
            g_serverThread = std::thread(ServerLoop);
            g_ipcLogger.Log("Live IPC bridge listening on %ls", PIPE_NAME);
        } catch (...) {
            g_running.store(false, std::memory_order_release);
            CloseHandle(g_stopEvent);
            g_stopEvent = nullptr;
        }
    }

    void Stop() noexcept {
        if (!g_running.exchange(false, std::memory_order_acq_rel)) return;
        LauncherRemote::Close();
        if (g_stopEvent != nullptr) SetEvent(g_stopEvent);
        if (g_serverThread.joinable()) g_serverThread.join();
        if (g_stopEvent != nullptr) {
            CloseHandle(g_stopEvent);
            g_stopEvent = nullptr;
        }
    }
} // namespace LauncherIpcBridge
