#include "Core/ModRuntimeLifecycle.h"

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "ConfigManager.h"
#include "Gui.h"
#include "Hooks/GameHook.h"
#include "Logger.h"
#include "Menu/Keybind.h"
#include "Menu/Sections/Settings/GraphicsSection.h"
#include "Menu/Sections/World/MapLoaderSection.h"
#include "Render/Renderer.h"
#include "Utils/AIDirector.h"
#include "Utils/ActorUtils.h"
#include "Utils/AssetOverrideManager.h"
#include "Utils/DiscordPresence.h"
#include "Utils/EquipmentApplication.h"
#include "Utils/FreeCameraManager.h"
#include "Utils/GameBuildInfo.h"
#include "Utils/LauncherIpcBridge.h"
#include "Utils/UpdateChecker.h"

namespace {
    enum class StartedStep : std::uint8_t { None, GameHook, Renderer, AssetOverrides, RuntimeSubsystems };

    Logger logger{"ModRuntimeLifecycle", Logger::FlushMode::Immediate};
    Renderer renderer;
    std::atomic<bool> active{false};
    std::atomic<bool> stopRequested{false};
    StartedStep startedStep = StartedStep::None;
    std::mutex workerMutex;
    // Never destroyed: it still runs when the game closes, and destroying a running std::thread ends in a crash.
    std::thread& startupWorker = *new std::thread;
    std::mutex maintenanceMutex;
    std::condition_variable maintenanceWake;

    void ShutdownStarted() noexcept {
        if (startedStep >= StartedStep::Renderer) renderer.Cleanup();
        if (!ConfigManager::Get().Flush()) logger.Log("Deferred configuration could not be flushed during shutdown");

        if (startedStep >= StartedStep::RuntimeSubsystems) {
            LauncherIpcBridge::Stop();
            AIDirector::Get().PrepareForRuntimeShutdown();
        }

        if (startedStep >= StartedStep::AssetOverrides &&
            !GameHook::Get().ExecuteOnGameThreadAndWait([](const RuntimeContextSnapshot& runtime) {
                KeybindRuntime::PrepareForRuntimeShutdown(runtime);
                if (startedStep >= StartedStep::RuntimeSubsystems) {
                    DiscordPresence::Shutdown();
                    FreeCameraManager::Get().PrepareForRuntimeShutdown(runtime);
                    EquipmentApplication::AbortRuntimeTransactionsForShutdown();
                }
                AssetOverrideManager::Get().PrepareForRuntimeShutdown();
            })) {
            logger.Log("Game-thread runtime cleanup could not be completed");
        }

        GameHook::Get().Quiesce();
        if (startedStep >= StartedStep::Renderer) MapLoaderSection::OnRuntimeShutdown();
        if (startedStep >= StartedStep::RuntimeSubsystems) {
            FreeCameraManager::Get().OnRuntimeShutdown();
            EquipmentApplication::OnRuntimeShutdown();
            AIDirector::Get().OnRuntimeShutdown();
            ActorUtils::OnRuntimeShutdown();
        }
        if (startedStep >= StartedStep::Renderer) KeybindRuntime::OnRuntimeShutdown();
        if (startedStep >= StartedStep::AssetOverrides) AssetOverrideManager::Get().Shutdown();
        GameHook::Get().Unhook();
        if (!ConfigManager::Get().Flush()) logger.Log("Final configuration flush failed");
        Logger::Flush();
        startedStep = StartedStep::None;
        active.store(false, std::memory_order_release);
    }

    [[nodiscard]] bool ContinueStartup(StartedStep completedStep) noexcept {
        startedStep = completedStep;
        if (!stopRequested.load(std::memory_order_acquire)) return true;
        ShutdownStarted();
        return false;
    }

    void FailStartup(const char* step) noexcept {
        logger.Log("Startup failed at %s", step);
        ShutdownStarted();
    }

    std::atomic<DWORD> noticeThread{0};

    void ShowUnsupportedGameNotice() noexcept {
        noticeThread.store(GetCurrentThreadId(), std::memory_order_release);
        MessageBoxW(nullptr,
                    L"This version of Half Sword is not the one Half Sword Enhancer was made for, so the mod stays "
                    L"off and the game runs without it.\n\nUpdate Half Sword Enhancer from its launcher once a version "
                    L"for this game update is out.",
                    L"Half Sword Enhancer", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST);
        noticeThread.store(0, std::memory_order_release);
    }

    // The startup worker may sit in the notice; Stop() has to close it before it can join the worker.
    void CloseUnsupportedGameNotice() noexcept {
        while (const DWORD thread = noticeThread.load(std::memory_order_acquire)) {
            EnumThreadWindows(
                thread,
                [](HWND window, LPARAM) -> BOOL {
                    PostMessageW(window, WM_CLOSE, 0, 0);
                    return TRUE;
                },
                0);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }

    void StartWorker() noexcept {
        try {
            if (!GameBuildInfo::IsSupportedExecutable()) {
                FailStartup("unsupported game executable");
                ShowUnsupportedGameNotice();
                return;
            }
            if (!EngineMemory::Initialize()) {
                FailStartup("engine memory allocator signature");
                return;
            }
            if (!GameHook::Get().Hook()) {
                FailStartup("game hook");
                return;
            }
            if (!ContinueStartup(StartedStep::GameHook)) return;

            if (!renderer.Hook()) {
                FailStartup("renderer hook");
                return;
            }
            if (!ContinueStartup(StartedStep::Renderer)) return;

            if (!AssetOverrideManager::Get().Initialize()) {
                FailStartup("asset overrides");
                return;
            }
            if (!ContinueStartup(StartedStep::AssetOverrides)) return;

            FreeCameraManager::Get().OnRuntimeStart();
            DiscordPresence::Start();
            LauncherIpcBridge::Start();
            if (!ContinueStartup(StartedStep::RuntimeSubsystems)) return;
        } catch (...) {
            FailStartup("startup exception");
            return;
        }

        try {
            GraphicsSection::ApplyOnStartup();
        } catch (...) {
            logger.Log("Non-critical graphics startup settings failed");
        }

        if (!GameHook::QueueAction([](const RuntimeContextSnapshot&) {
                if (!renderer.HookSwapChainAfterStartup()) logger.Log("Failed to hook the game swap chain");
            })) {
            FailStartup("deferred renderer hook");
            return;
        }

        UpdateChecker::CheckOnStartup();

        // A failed round must not end maintenance: the runtime stays active until Stop, so it keeps flushing.
        bool failureLogged = false;
        for (;;) {
            try {
                {
                    std::unique_lock lock(maintenanceMutex);
                    if (maintenanceWake.wait_for(lock, std::chrono::milliseconds(500), [] {
                            return stopRequested.load(std::memory_order_acquire);
                        }))
                        break;
                }
                (void)ConfigManager::Get().Flush();
                DiscordPresence::Poll();
                Logger::Flush();
            } catch (...) {
                if (!failureLogged) logger.Log("Maintenance round failed; later failures are not logged");
                failureLogged = true;
            }
        }
    }
}

void ModRuntimeLifecycle::StartAsync() noexcept {
    std::lock_guard lock(workerMutex);
    if (active.load(std::memory_order_acquire)) return;
    if (startupWorker.joinable()) startupWorker.join();

    stopRequested.store(false, std::memory_order_release);
    active.store(true, std::memory_order_release);
    try {
        startupWorker = std::thread(StartWorker);
    } catch (...) {
        logger.Log("Failed to create startup worker");
        active.store(false, std::memory_order_release);
    }
}

bool ModRuntimeLifecycle::Stop() noexcept {
    if (GameHook::Get().IsGameThread() || renderer.IsInCallback() || Gui::Get().IsInCallback()) {
        logger.Log("Runtime shutdown must be requested outside game/render/window callbacks");
        return false;
    }

    std::lock_guard lock(workerMutex);
    {
        const std::lock_guard maintenanceLock(maintenanceMutex);
        stopRequested.store(true, std::memory_order_release);
    }
    maintenanceWake.notify_all();
    CloseUnsupportedGameNotice();
    if (startupWorker.joinable()) startupWorker.join();
    if (!active.load(std::memory_order_acquire)) return true;

    ShutdownStarted();
    return true;
}
