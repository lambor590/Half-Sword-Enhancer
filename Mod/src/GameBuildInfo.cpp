#include "Utils/GameBuildInfo.h"

#include <Windows.h>

#include <cstddef>

#include "SDK/Engine_classes.hpp"
#include "SDK/Engine_parameters.hpp"
#include "Logger.h"
#include "Version.h"

GameBuildInfo& GameBuildInfo::Get() {
    static GameBuildInfo instance;
    return instance;
}

bool GameBuildInfo::IsSupportedExecutable() noexcept {
    const auto* image = reinterpret_cast<const std::byte*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image + dos->e_lfanew);
    return headers->FileHeader.TimeDateStamp == HSE_TARGET_IMAGE_TIMESTAMP &&
           headers->OptionalHeader.SizeOfImage == HSE_TARGET_IMAGE_SIZE;
}

void GameBuildInfo::Query() {
    static Logger logger{"Compat"};
    auto& info = Get();
    if (info.queryStarted.test_and_set(std::memory_order_acq_rel)) return;

    auto* systemLibraryClass = SDK::UKismetSystemLibrary::StaticClass();
    auto* getBuildVersion =
        systemLibraryClass ? systemLibraryClass->GetFunction("KismetSystemLibrary", "GetBuildVersion") : nullptr;
    auto* systemLibrary = getBuildVersion ? SDK::UKismetSystemLibrary::GetDefaultObj() : nullptr;
    if (!systemLibrary) {
        logger.Log("Game build version is unavailable");
        return;
    }

    SDK::Params::KismetSystemLibrary_GetBuildVersion params{};
    const auto flags = getBuildVersion->FunctionFlags;
    getBuildVersion->FunctionFlags |= 0x400;
    systemLibrary->ProcessEvent(getBuildVersion, &params);
    getBuildVersion->FunctionFlags = flags;
    info.buildVersion = params.ReturnValue.ToString();

    logger.Log("Game Build: %s", info.buildVersion.c_str());

    if (info.buildVersion != HSE_TARGET_BUILD) {
        logger.Log("WARNING: Build mismatch! Expected: %s", HSE_TARGET_BUILD);
        info.mismatchDetected.store(true, std::memory_order_release);
    }
}
