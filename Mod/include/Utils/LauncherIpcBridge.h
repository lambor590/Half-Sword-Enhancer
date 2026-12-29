#pragma once

// Local user-only Named Pipe JSON-RPC server (`\\.\pipe\HalfSwordEnhancer.LiveIpc.v1`)
// bridging Half Sword Enhancer and the HSE Launcher for live status, hot-reloading asset overrides,
// and live preset catalog notifications. Zero network sockets; idle thread sleeps on Win32 events.
namespace LauncherIpcBridge {
    void Start() noexcept;
    void Stop() noexcept;
}
