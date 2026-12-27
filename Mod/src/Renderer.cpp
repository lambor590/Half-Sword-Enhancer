#include <algorithm>
#include <bit>
#include <utility>
#include "Render/Renderer.h"
#include "MemoryUtils.h"
#include "Gui.h"
#include "Utils/LauncherRemote.h"

using namespace Microsoft::WRL;

thread_local std::uint32_t Renderer::currentCallbackDepth = 0;

namespace {
    constexpr int VMT_PRESENT_OFFSET = 8;
    constexpr int VMT_RESIZE_BUFFERS_OFFSET = 13;
    constexpr int VMT_RESIZE_BUFFERS1_OFFSET = 39;
    constexpr int VMT_CREATE_SWAP_CHAIN_OFFSET = 10;
    constexpr int VMT_CREATE_SWAP_CHAIN_FOR_HWND_OFFSET = 15;
    constexpr UINT D3D12_SKIP_LOG_LIMIT = 8;
    constexpr UINT SYNC_TIMEOUT_MS = 500;
    constexpr UINT64 FENCE_INCREMENT = 1;

    Renderer* g_Renderer = nullptr;

    template <typename Function> bool PlaceVtableHook(uintptr_t* entry, Function detour, Function& original) noexcept {
        DWORD oldProtection = 0;
        if (!entry || !detour || !VirtualProtect(entry, sizeof(*entry), PAGE_READWRITE, &oldProtection)) return false;

        auto* slot = reinterpret_cast<PVOID volatile*>(entry);
        const auto detourPointer = reinterpret_cast<PVOID>(detour);
        const PVOID current = InterlockedCompareExchangePointer(slot, nullptr, nullptr);
        const PVOID replaced = current ? InterlockedCompareExchangePointer(slot, detourPointer, current) : nullptr;

        DWORD unused = 0;
        VirtualProtect(entry, sizeof(*entry), oldProtection, &unused);
        if (!current || current == detourPointer || replaced != current) return false;

        original = reinterpret_cast<Function>(current);
        return true;
    }

    template <typename Function> void RemoveVtableHook(uintptr_t* entry, Function detour, Function original) noexcept {
        DWORD oldProtection = 0;
        if (!entry || !detour || !original || !VirtualProtect(entry, sizeof(*entry), PAGE_READWRITE, &oldProtection)) {
            return;
        }

        InterlockedCompareExchangePointer(
            reinterpret_cast<PVOID volatile*>(entry), reinterpret_cast<PVOID>(original), reinterpret_cast<PVOID>(detour)
        );

        DWORD unused = 0;
        VirtualProtect(entry, sizeof(*entry), oldProtection, &unused);
    }

    // Overlays such as Steam's inline-hook whatever Present the vtable holds each time a swap chain is created, but
    // keep a single original. Once HSE's function is in the vtable they hook both it and DXGI's, so forwarding to DXGI
    // comes back here and never ends. A nested call for the same swap chain is that loop.
    class NestedCall {
    public:
        NestedCall(IDXGISwapChain*& active, IDXGISwapChain* swapChain) noexcept
            : active(active), outer(std::exchange(active, swapChain)), nested(outer == swapChain) {}
        ~NestedCall() { active = outer; }
        NestedCall(const NestedCall&) = delete;
        NestedCall& operator=(const NestedCall&) = delete;

        explicit operator bool() const noexcept { return nested; }

    private:
        IDXGISwapChain*& active;
        IDXGISwapChain* outer;
        bool nested;
    };

    thread_local IDXGISwapChain* presenting = nullptr;
    thread_local IDXGISwapChain* resizing = nullptr;

    template <typename Function> Function CreateDirectEntry(Function original) {
        return std::bit_cast<Function>(MemoryUtils::CreateUnhookedEntry(std::bit_cast<uintptr_t>(original)));
    }

    template <typename Function> void DestroyDirectEntry(Function& entry) noexcept {
        MemoryUtils::DestroyUnhookedEntry(std::bit_cast<uintptr_t>(std::exchange(entry, nullptr)));
    }

    [[nodiscard]] bool IsUnrealWindow(HWND window) noexcept {
        constexpr std::wstring_view UNREAL_WINDOW_CLASS = L"UnrealWindow";
        wchar_t className[UNREAL_WINDOW_CLASS.size() + 2]{};
        const int length = GetClassNameW(window, className, static_cast<int>(std::size(className)));
        return std::wstring_view(className, length > 0 ? static_cast<std::size_t>(length) : 0) == UNREAL_WINDOW_CLASS;
    }

    struct D3D11OutputStateGuard {
        ID3D11DeviceContext* context = nullptr;
        ID3D11RenderTargetView* renderTargets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
        ID3D11DepthStencilView* depthStencil = nullptr;
        explicit D3D11OutputStateGuard(ID3D11DeviceContext* ctx) noexcept : context(ctx) {
            context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, renderTargets, &depthStencil);
        }

        ~D3D11OutputStateGuard() noexcept {
            context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, renderTargets, depthStencil);

            for (ID3D11RenderTargetView* renderTarget : renderTargets) {
                if (renderTarget) renderTarget->Release();
            }
            if (depthStencil) depthStencil->Release();
        }

        D3D11OutputStateGuard(const D3D11OutputStateGuard&) = delete;
        D3D11OutputStateGuard& operator=(const D3D11OutputStateGuard&) = delete;
    };

    static inline D3D12_RESOURCE_BARRIER TransitionBarrier(
        ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after
    ) noexcept {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = resource;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = before;
        barrier.Transition.StateAfter = after;
        return barrier;
    }
}

HRESULT __fastcall HookOnPresent(IDXGISwapChain* pThis, UINT syncInterval, UINT flags) noexcept {
    auto& renderer = *g_Renderer;
    const Renderer::CallbackLease callback{renderer};
    const NestedCall nested(presenting, pThis);
    if (nested) return renderer.directPresent ? renderer.directPresent(pThis, syncInterval, flags) : S_OK;

    if (callback.DispatchHooks()) renderer.OnPresent(pThis, flags);
    const auto original = renderer.originalPresent;
    return original ? original(pThis, syncInterval, flags) : E_FAIL;
}

HRESULT __fastcall HookOnResizeBuffers(
    IDXGISwapChain* pThis, UINT bufferCount, UINT width, UINT height, DXGI_FORMAT newFormat, UINT swapChainFlags
) noexcept {
    auto& renderer = *g_Renderer;
    const Renderer::CallbackLease callback{renderer};
    const NestedCall nested(resizing, pThis);
    if (nested) {
        const auto direct = renderer.directResizeBuffers;
        return direct ? direct(pThis, bufferCount, width, height, newFormat, swapChainFlags) : E_FAIL;
    }

    const bool overlayResized = callback.DispatchHooks() && renderer.BeforeResizeBuffers(pThis);
    const auto original = renderer.originalResizeBuffers;
    const HRESULT result = original ? original(pThis, bufferCount, width, height, newFormat, swapChainFlags) : E_FAIL;
    if (overlayResized) renderer.AfterResizeBuffers(result);
    return result;
}

HRESULT __fastcall HookOnResizeBuffers1(
    IDXGISwapChain3* pThis, UINT bufferCount, UINT width, UINT height, DXGI_FORMAT newFormat, UINT swapChainFlags,
    const UINT* creationNodeMask, IUnknown* const* presentQueue
) noexcept {
    auto& renderer = *g_Renderer;
    const Renderer::CallbackLease callback{renderer};
    const NestedCall nested(resizing, pThis);
    if (nested) {
        const auto direct = renderer.directResizeBuffers1;
        return direct ? direct(
                            pThis, bufferCount, width, height, newFormat, swapChainFlags, creationNodeMask, presentQueue
                        )
                      : E_FAIL;
    }

    const bool overlayResized = callback.DispatchHooks() && renderer.BeforeResizeBuffers(pThis);
    const auto original = renderer.originalResizeBuffers1;
    const HRESULT result =
        original
            ? original(pThis, bufferCount, width, height, newFormat, swapChainFlags, creationNodeMask, presentQueue)
            : E_FAIL;
    if (callback.DispatchHooks() && SUCCEEDED(result) && presentQueue && bufferCount > 0) {
        renderer.RememberSwapChainQueue(pThis, presentQueue[0]);
    }
    if (overlayResized) renderer.AfterResizeBuffers(result);
    return result;
}

HRESULT __fastcall HookOnCreateSwapChain(
    IDXGIFactory* pThis, IUnknown* pDevice, DXGI_SWAP_CHAIN_DESC* pDesc, IDXGISwapChain** ppSwapChain
) noexcept {
    auto& renderer = *g_Renderer;
    const Renderer::CallbackLease callback{renderer};
    const auto original = std::bit_cast<CreateSwapChain>(
        renderer.createSwapChainReturnAddress ? renderer.createSwapChainReturnAddress : renderer.createSwapChainAddress
    );
    const HRESULT result = original ? original(pThis, pDevice, pDesc, ppSwapChain) : E_FAIL;
    if (callback.DispatchHooks() && SUCCEEDED(result) && ppSwapChain)
        renderer.RememberSwapChainQueue(*ppSwapChain, pDevice);
    return result;
}

HRESULT __fastcall HookOnCreateSwapChainForHwnd(
    IDXGIFactory2* pThis, IUnknown* pDevice, HWND hWnd, const DXGI_SWAP_CHAIN_DESC1* pDesc,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc, IDXGIOutput* pRestrictToOutput,
    IDXGISwapChain1** ppSwapChain
) noexcept {
    auto& renderer = *g_Renderer;
    const Renderer::CallbackLease callback{renderer};
    const auto original = std::bit_cast<CreateSwapChainForHwnd>(
        renderer.createSwapChainForHwndReturnAddress ? renderer.createSwapChainForHwndReturnAddress
                                                     : renderer.createSwapChainForHwndAddress
    );
    const HRESULT result =
        original ? original(pThis, pDevice, hWnd, pDesc, pFullscreenDesc, pRestrictToOutput, ppSwapChain) : E_FAIL;
    if (callback.DispatchHooks() && SUCCEEDED(result) && ppSwapChain)
        renderer.RememberSwapChainQueue(*ppSwapChain, pDevice);
    return result;
}

bool Renderer::BeginCallback() noexcept {
    auto callback = callbackState.load(std::memory_order_acquire);
    for (;;) {
        if ((callback & CALLBACK_COUNT_MASK) == CALLBACK_COUNT_MASK) {
            callbackState.wait(callback, std::memory_order_acquire);
            callback = callbackState.load(std::memory_order_acquire);
            continue;
        }
        if (callbackState
                .compare_exchange_weak(callback, callback + 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
            callback += 1;
            auto phase = CallbackPhaseOf(callback);
            while (phase == CallbackPhase::Exclusive || phase == CallbackPhase::Installing) {
                callbackState.wait(callback, std::memory_order_acquire);
                callback = callbackState.load(std::memory_order_acquire);
                phase = CallbackPhaseOf(callback);
            }
            return phase == CallbackPhase::Running;
        }
    }
}

void Renderer::EndCallback() noexcept {
    callbackState.fetch_sub(1, std::memory_order_acq_rel);
    callbackState.notify_all();
}

void Renderer::TransitionCallbackPhase(CallbackPhase phase) noexcept {
    auto callback = callbackState.load(std::memory_order_acquire);
    for (;;) {
        const auto updated = CallbackState(phase, callback & CALLBACK_COUNT_MASK);
        if (callbackState
                .compare_exchange_weak(callback, updated, std::memory_order_acq_rel, std::memory_order_acquire)) {
            callbackState.notify_all();
            return;
        }
    }
}

void Renderer::BeginInstall() noexcept {
    auto callback = callbackState.load(std::memory_order_acquire);
    for (;;) {
        if (CallbackPhaseOf(callback) == CallbackPhase::Unhooked && (callback & CALLBACK_COUNT_MASK) == 0 &&
            callbackState.compare_exchange_weak(
                callback, CallbackState(CallbackPhase::Installing), std::memory_order_acq_rel, std::memory_order_acquire
            )) {
            return;
        }
        callbackState.wait(callback, std::memory_order_acquire);
        callback = callbackState.load(std::memory_order_acquire);
    }
}

void Renderer::CompleteInstall(bool success) noexcept {
    TransitionCallbackPhase(success ? CallbackPhase::Running : CallbackPhase::Unhooked);
}

void Renderer::QuiesceCallbacks() noexcept {
    auto callback = callbackState.load(std::memory_order_acquire);
    for (;;) {
        auto phase = CallbackPhaseOf(callback);
        if (phase == CallbackPhase::Exclusive || phase == CallbackPhase::Unhooked) return;
        if (phase == CallbackPhase::Running) {
            const auto draining = CallbackState(CallbackPhase::Draining, callback & CALLBACK_COUNT_MASK);
            if (!callbackState
                     .compare_exchange_weak(callback, draining, std::memory_order_acq_rel, std::memory_order_acquire)) {
                continue;
            }
            callback = draining;
            phase = CallbackPhase::Draining;
        }
        if (phase == CallbackPhase::Installing) {
            const auto exclusive = CallbackState(CallbackPhase::Exclusive, callback & CALLBACK_COUNT_MASK);
            if (callbackState
                    .compare_exchange_weak(callback, exclusive, std::memory_order_acq_rel, std::memory_order_acquire)) {
                return;
            }
            continue;
        }
        if (phase == CallbackPhase::Draining && (callback & CALLBACK_COUNT_MASK) == 0) {
            if (callbackState.compare_exchange_weak(
                    callback, CallbackState(CallbackPhase::Exclusive), std::memory_order_acq_rel,
                    std::memory_order_acquire
                )) {
                return;
            }
            continue;
        }
        callbackState.wait(callback, std::memory_order_acquire);
        callback = callbackState.load(std::memory_order_acquire);
    }
}

void Renderer::CompleteUnhook() noexcept {
    TransitionCallbackPhase(CallbackPhase::Retiring);

    auto callback = callbackState.load(std::memory_order_acquire);
    for (;;) {
        if (CallbackPhaseOf(callback) == CallbackPhase::Retiring && (callback & CALLBACK_COUNT_MASK) == 0 &&
            callbackState.compare_exchange_weak(
                callback, CallbackState(CallbackPhase::Unhooked), std::memory_order_acq_rel, std::memory_order_acquire
            )) {
            callbackState.notify_all();
            return;
        }
        callbackState.wait(callback, std::memory_order_acquire);
        callback = callbackState.load(std::memory_order_acquire);
    }
}

bool Renderer::Hook() {
    std::lock_guard lock(hookMutex);
    BeginInstall();
    g_Renderer = this;

    if (!HookFactory()) {
        logger.Log("DXGI factory hooks unavailable; D3D12 command queue capture may be unavailable");
    }

    CompleteInstall(true);
    return true;
}

bool Renderer::HookSwapChainAfterStartup() {
    std::lock_guard lock(hookMutex);
    if (CallbackPhaseOf(callbackState.load(std::memory_order_acquire)) == CallbackPhase::Unhooked) return false;
    if (swapChainHooked) return true;

    // Dummy creation can call the factory hooks, so leave callbacks running until it completes.
    IDXGISwapChain* dummySwapChain = CreateDummySwapChain();
    if (!dummySwapChain) return false;

    QuiesceCallbacks();
    const bool hooked = HookSwapChain(dummySwapChain);
    if (!hooked) {
        logger.Log("Failed to hook swap chain");
        UnhookSwapChain();
    }
    swapChainHooked = hooked;
    CompleteInstall(true);
    return hooked;
}

void Renderer::OnPresent(IDXGISwapChain* pThis, UINT flags) noexcept {
    try {
        if (state.inResize) [[unlikely]]
            return;
        if (flags & DXGI_PRESENT_TEST) [[unlikely]]
            return;

        if (pThis != swapChain.Get()) [[unlikely]] {
            if (!IsOverlaySwapChain(pThis)) return;
            if (swapChain.Get()) {
                logger.Log("Swap chain changed, recreating overlay resources");
                ReleaseD3DResourcesForResize();
            }
        }

        if (state.needsInit) [[unlikely]] {
            const ULONGLONG nowMs = GetTickCount64();
            if (nowMs < state.initRetryAtMs) return;
            if (!InitD3DResources(pThis)) [[unlikely]] {
                state.initRetryAtMs = nowMs + 1000;
                return;
            }
            state.needsInit = false;
        }

        if (!state.imguiRendererReady) [[unlikely]]
            return;
        LauncherRemote::Pump();
        if (!Gui::NeedsRendering()) [[likely]]
            return;

        if (state.backend == RenderBackend::D3D11)
            RenderFrameD3D11();
        else if (state.backend == RenderBackend::D3D12)
            RenderFrameD3D12();
    } catch (...) {
        state.needsInit = true;
        ReleaseD3DResourcesForResize();
        ReleaseImGuiRenderer();
    }
}

bool Renderer::IsOverlaySwapChain(IDXGISwapChain* candidate) noexcept {
    if (candidate == ignoredSwapChain.load(std::memory_order_relaxed)) return false;

    // Slate popups such as notifications present their own swap chains every frame; following them would rebuild
    // the overlay twice per frame. Other in-process windows, such as the UE4SS GUI console, share the hooked DXGI
    // vtable and must never own the overlay.
    DXGI_SWAP_CHAIN_DESC desc{};
    const bool knownWindow = windowHandle && IsWindow(windowHandle);
    const bool overlayWindow =
        SUCCEEDED(candidate->GetDesc(&desc)) &&
        (knownWindow ? desc.OutputWindow == windowHandle : IsUnrealWindow(desc.OutputWindow));
    if (!overlayWindow) ignoredSwapChain.store(candidate, std::memory_order_relaxed);
    return overlayWindow;
}

void Renderer::RememberSwapChainQueue(IDXGISwapChain* owner, IUnknown* queueCandidate) noexcept {
    // A new swap chain can reuse the address of an ignored one.
    if (owner && owner == ignoredSwapChain.load(std::memory_order_relaxed))
        ignoredSwapChain.store(nullptr, std::memory_order_relaxed);

    ComPtr<ID3D12CommandQueue> queue;
    if (!owner || !queueCandidate || FAILED(queueCandidate->QueryInterface(IID_PPV_ARGS(&queue))) ||
        queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT)
        return;

    const std::scoped_lock lock(swapChainQueueMutex);
    auto slot = std::ranges::find(swapChainQueues, owner, &SwapChainQueue::swapChain);
    if (slot == swapChainQueues.end()) slot = std::ranges::min_element(swapChainQueues, {}, &SwapChainQueue::sequence);
    *slot = {owner, std::move(queue), ++swapChainQueueSequence};
}

ComPtr<ID3D12CommandQueue> Renderer::FindSwapChainQueue(IDXGISwapChain* owner) noexcept {
    const std::scoped_lock lock(swapChainQueueMutex);
    const auto match = std::ranges::find(swapChainQueues, owner, &SwapChainQueue::swapChain);
    if (match != swapChainQueues.end()) return match->queue;
    return std::ranges::max_element(swapChainQueues, {}, &SwapChainQueue::sequence)->queue;
}

bool Renderer::BeforeResizeBuffers(IDXGISwapChain* resized) noexcept {
    if (!resized || resized != overlaySwapChain.load(std::memory_order_acquire)) return false;
    state.inResize = true;

    ReleaseD3DResourcesForResize();
    return true;
}

void Renderer::AfterResizeBuffers(HRESULT result) noexcept {
    state.inResize = false;
    state.needsInit = true;
    state.initRetryAtMs = 0;

    if (FAILED(result)) [[unlikely]] {
        logger.Log("ResizeBuffers failed: 0x%08X", result);
    }
}

void Renderer::RenderFrameD3D11() noexcept {
    ID3D11RenderTargetView* renderTargetView = d3d11RenderTarget.Get();
    if (!renderTargetView) [[unlikely]]
        return;

    [[maybe_unused]] const D3D11OutputStateGuard stateGuard{d3d11Context.Get()};
    d3d11Context->OMSetRenderTargets(1, &renderTargetView, nullptr);
    ImGui_ImplDX11_NewFrame();
    Gui::Get().Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

void Renderer::RenderFrameD3D12() noexcept {
    ID3D12CommandQueue* const queue = commandQueue.Get();
    IDXGISwapChain3* const sc = swapChain3.Get();
    ID3D12GraphicsCommandList* const commandList = d3d12CommandList.Get();
    ID3D12DescriptorHeap* const srvHeap = d3d12SrvHeap.Get();
    ID3D12Fence* const fencePtr = fence.Get();
    if (!queue || !sc || !commandList || !srvHeap || !fencePtr) [[unlikely]]
        return;

    const UINT bufferIdx = sc->GetCurrentBackBufferIndex();
    if (bufferIdx >= d3d12FrameTargets.size()) [[unlikely]] {
        if (d3d12SkipLogCount < D3D12_SKIP_LOG_LIMIT) {
            logger.Log(
                "D3D12 overlay skipped: buffer index %u outside %zu frame targets", bufferIdx, d3d12FrameTargets.size()
            );
            ++d3d12SkipLogCount;
        }
        return;
    }

    D3D12FrameTarget& target = d3d12FrameTargets[bufferIdx];
    if (!target.backbuffer.Get() || !target.commandAllocator.Get() || !target.renderTarget.ptr) [[unlikely]] {
        if (d3d12SkipLogCount < D3D12_SKIP_LOG_LIMIT) {
            logger.Log(
                "D3D12 overlay skipped: incomplete frame target %u backbuffer=%d allocator=%d rtv=%llu", bufferIdx,
                target.backbuffer.Get() != nullptr, target.commandAllocator.Get() != nullptr,
                static_cast<unsigned long long>(target.renderTarget.ptr)
            );
            ++d3d12SkipLogCount;
        }
        return;
    }

    if (target.fenceValue && fencePtr->GetCompletedValue() < target.fenceValue) [[unlikely]]
        return;

    const HRESULT allocatorResult = target.commandAllocator->Reset();
    const HRESULT listResult =
        SUCCEEDED(allocatorResult) ? commandList->Reset(target.commandAllocator.Get(), nullptr) : allocatorResult;
    if (FAILED(listResult)) [[unlikely]] {
        logger.Log(
            "Failed to reset D3D12 overlay command resources: 0x%08X device=0x%08X", listResult,
            d3d12Device.Get() ? d3d12Device->GetDeviceRemovedReason() : S_OK
        );
        return;
    }

    D3D12_RESOURCE_BARRIER barrier =
        TransitionBarrier(target.backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    commandList->ResourceBarrier(1, &barrier);
    commandList->OMSetRenderTargets(1, &target.renderTarget, FALSE, nullptr);

    ID3D12DescriptorHeap* descriptorHeaps[] = {srvHeap};
    commandList->SetDescriptorHeaps(1, descriptorHeaps);
    ImGui_ImplDX12_NewFrame();
    Gui::Get().Render();
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), commandList);

    barrier =
        TransitionBarrier(target.backbuffer.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    commandList->ResourceBarrier(1, &barrier);

    HRESULT result = commandList->Close();
    if (FAILED(result)) [[unlikely]] {
        logger.Log(
            "Failed to close D3D12 overlay command list: 0x%08X device=0x%08X", result,
            d3d12Device.Get() ? d3d12Device->GetDeviceRemovedReason() : S_OK
        );
        return;
    }

    ID3D12CommandList* commandLists[] = {commandList};
    queue->ExecuteCommandLists(1, commandLists);

    ++fenceValue;
    result = queue->Signal(fencePtr, fenceValue);
    if (FAILED(result)) [[unlikely]] {
        logger.Log(
            "Failed to signal D3D12 overlay fence: 0x%08X device=0x%08X", result,
            d3d12Device.Get() ? d3d12Device->GetDeviceRemovedReason() : S_OK
        );
        return;
    }
    target.fenceValue = fenceValue;
}

bool Renderer::InitOrReinitImGui() noexcept {
    if (!state.imguiContextReady) {
        ImGui::CreateContext();
        ImGui_ImplWin32_Init(windowHandle);
        Gui::Get().Init(windowHandle);
        Gui::Get().Setup();
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableSetMousePos;
        state.imguiContextReady = true;
    }

    if (!state.imguiRendererReady) {
        bool rendererReady = false;
        if (state.backend == RenderBackend::D3D11) {
            rendererReady = ImGui_ImplDX11_Init(d3d11Device.Get(), d3d11Context.Get());
            if (rendererReady) imguiD3D11Device = d3d11Device.Get();
        } else {
            ImGui_ImplDX12_InitInfo initInfo{};
            initInfo.Device = d3d12Device.Get();
            initInfo.CommandQueue = commandQueue.Get();
            initInfo.NumFramesInFlight = static_cast<int>(state.bufferCount);
            initInfo.RTVFormat = d3d12RenderTargetFormat;
            initInfo.UserData = this;
            initInfo.SrvDescriptorHeap = d3d12SrvHeap.Get();
            initInfo.SrvDescriptorAllocFn = &Renderer::AllocateD3D12SrvDescriptor;
            initInfo.SrvDescriptorFreeFn = &Renderer::FreeD3D12SrvDescriptor;
            rendererReady = ImGui_ImplDX12_Init(&initInfo);
            if (rendererReady) {
                imguiD3D12RenderTargetFormat = d3d12RenderTargetFormat;
                imguiD3D12BufferCount = state.bufferCount;
                imguiD3D12CommandQueue = commandQueue.Get();
            }
        }
        if (!rendererReady) [[unlikely]] {
            logger.Log("Failed to initialize ImGui renderer backend");
            return false;
        }
        state.imguiRendererReady = true;
        state.imguiBackend = state.backend;
    }
    return true;
}

bool Renderer::CreateD3D12SrvHeap() noexcept {
    D3D12_DESCRIPTOR_HEAP_DESC srvHeapDesc{};
    srvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvHeapDesc.NumDescriptors = D3D12_SRV_DESCRIPTOR_COUNT;
    srvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(d3d12Device->CreateDescriptorHeap(&srvHeapDesc, IID_PPV_ARGS(&d3d12SrvHeap)))) [[unlikely]] {
        logger.Log("Failed to create D3D12 SRV descriptor heap");
        return false;
    }
    d3d12SrvDescriptorSize = d3d12Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    d3d12NextSrvDescriptor = 0;
    d3d12FreeSrvDescriptorCount = 0;
    return true;
}

bool Renderer::CreateD3D12RenderTargets() {
    ReleaseRenderTargets();

    D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc{};
    rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvHeapDesc.NumDescriptors = state.bufferCount;
    if (FAILED(d3d12Device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&d3d12RtvHeap)))) [[unlikely]] {
        logger.Log("Failed to create D3D12 RTV descriptor heap");
        return false;
    }
    d3d12RtvDescriptorSize = d3d12Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    d3d12FrameTargets.resize(state.bufferCount);
    D3D12_CPU_DESCRIPTOR_HANDLE renderTarget = d3d12RtvHeap->GetCPUDescriptorHandleForHeapStart();
    for (UINT bufferIdx = 0; bufferIdx < state.bufferCount; ++bufferIdx) {
        D3D12FrameTarget& target = d3d12FrameTargets[bufferIdx];
        target.renderTarget = renderTarget;
        if (FAILED(swapChain->GetBuffer(bufferIdx, IID_PPV_ARGS(&target.backbuffer))) ||
            FAILED(d3d12Device->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&target.commandAllocator)
            ))) [[unlikely]] {
            logger.Log("Failed to create D3D12 frame target %u", bufferIdx);
            ReleaseRenderTargets();
            return false;
        }
        d3d12Device->CreateRenderTargetView(target.backbuffer.Get(), nullptr, renderTarget);
        renderTarget.ptr += d3d12RtvDescriptorSize;
    }

    if (FAILED(d3d12Device->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, d3d12FrameTargets[0].commandAllocator.Get(), nullptr,
            IID_PPV_ARGS(&d3d12CommandList)
        )) ||
        FAILED(d3d12CommandList->Close())) [[unlikely]] {
        logger.Log("Failed to create D3D12 overlay command list");
        ReleaseRenderTargets();
        return false;
    }

    return true;
}

void Renderer::ReleaseRenderTargets() noexcept {
    d3d11RenderTarget.Reset();
    d3d12CommandList.Reset();
    d3d12FrameTargets.clear();
    d3d12RtvHeap.Reset();
    d3d12SkipLogCount = 0;
}

bool Renderer::InitD3DResources(IDXGISwapChain* sc) {
    swapChain = sc;
    overlaySwapChain.store(sc, std::memory_order_release);

    ComPtr<ID3D11Device> newD3D11Device;
    if (SUCCEEDED(sc->GetDevice(IID_PPV_ARGS(&newD3D11Device)))) [[likely]] {
        d3d11Device = std::move(newD3D11Device);
        state.backend = RenderBackend::D3D11;
        return InitD3D11();
    }

    ComPtr<ID3D12Device> newD3D12Device;
    if (SUCCEEDED(sc->GetDevice(IID_PPV_ARGS(&newD3D12Device)))) [[unlikely]] {
        const bool deviceChanged = d3d12Device.Get() && d3d12Device.Get() != newD3D12Device.Get();
        if (deviceChanged) {
            ReleaseImGuiRenderer();
            d3d12SrvHeap.Reset();
        }
        d3d12Device = std::move(newD3D12Device);
        state.backend = RenderBackend::D3D12;
        return InitD3D12();
    }

    logger.Log("Failed to get D3D device from swap chain");
    return false;
}

bool Renderer::InitD3D11() {
    d3d11Device->GetImmediateContext(&d3d11Context);

    DXGI_SWAP_CHAIN_DESC desc;
    swapChain->GetDesc(&desc);
    windowHandle = desc.OutputWindow;
    state.bufferCount = static_cast<uint8_t>(desc.BufferCount);

    ReleaseRenderTargets();
    ComPtr<ID3D11Texture2D> backbuffer;
    if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(&backbuffer))) ||
        FAILED(d3d11Device->CreateRenderTargetView(backbuffer.Get(), nullptr, &d3d11RenderTarget))) [[unlikely]] {
        logger.Log("Failed to create D3D11 render target");
        return false;
    }

    if (state.imguiRendererReady && imguiD3D11Device != d3d11Device.Get()) ReleaseImGuiRenderer();
    if (!InitOrReinitImGui()) [[unlikely]]
        return false;
    return true;
}

bool Renderer::InitD3D12() {
    commandQueue = FindSwapChainQueue(swapChain.Get());
    ComPtr<ID3D12Device> queueDevice;
    if (commandQueue.Get() &&
        (FAILED(commandQueue->GetDevice(IID_PPV_ARGS(&queueDevice))) || queueDevice.Get() != d3d12Device.Get())) {
        commandQueue.Reset();
    }

    if (!commandQueue.Get()) {
        if (!state.dx12QueueMissingLogged) {
            logger.Log("D3D12 command queue not captured yet");
            state.dx12QueueMissingLogged = true;
        }
        return false;
    }
    state.dx12QueueMissingLogged = false;

    if (!fence.Get() && FAILED(d3d12Device->CreateFence(fenceValue, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))))
        [[unlikely]] {
        logger.Log("Failed to initialize D3D12 core components");
        ReleaseGraphicsResources();
        return false;
    }

    if (FAILED(swapChain.As(&swapChain3))) [[unlikely]] {
        logger.Log("Failed to initialize D3D12 swap chain");
        ReleaseGraphicsResources();
        return false;
    }

    if (!fenceEvent) fenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    if (!fenceEvent) [[unlikely]] {
        logger.Log("Failed to create fence event");
        ReleaseGraphicsResources();
        return false;
    }
    ++fenceValue;

    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swapChain->GetDesc(&desc)) || desc.BufferCount == 0 || desc.BufferDesc.Format == DXGI_FORMAT_UNKNOWN) {
        logger.Log("Invalid D3D12 swap chain description");
        ReleaseGraphicsResources();
        return false;
    }
    windowHandle = desc.OutputWindow;
    state.bufferCount = static_cast<uint8_t>(desc.BufferCount);
    d3d12RenderTargetFormat = desc.BufferDesc.Format;
    const bool imguiBackendNeedsReset =
        state.imguiRendererReady &&
        (imguiD3D12RenderTargetFormat != d3d12RenderTargetFormat || imguiD3D12BufferCount != state.bufferCount ||
         imguiD3D12CommandQueue != commandQueue.Get());
    if (imguiBackendNeedsReset) ReleaseImGuiRenderer();

    if (!d3d12SrvHeap.Get() && !CreateD3D12SrvHeap()) [[unlikely]] {
        ReleaseGraphicsResources();
        return false;
    }

    if (!CreateD3D12RenderTargets()) [[unlikely]] {
        ReleaseGraphicsResources();
        return false;
    }

    if (!InitOrReinitImGui()) [[unlikely]] {
        ReleaseGraphicsResources();
        return false;
    }

    d3d12SkipLogCount = 0;
    return true;
}

bool Renderer::SignalAndWait() noexcept {
    ID3D12CommandQueue* const __restrict cmdQueue = commandQueue.Get();
    ID3D12Fence* const __restrict fencePtr = fence.Get();
    if (!cmdQueue || !fencePtr || !fenceEvent) [[unlikely]]
        return false;

    const UINT64 currentFence = fenceValue;

    if (FAILED(cmdQueue->Signal(fencePtr, currentFence)) ||
        (fencePtr->GetCompletedValue() < currentFence &&
         FAILED(fencePtr->SetEventOnCompletion(currentFence, fenceEvent)))) [[unlikely]] {
        return false;
    }

    if (fencePtr->GetCompletedValue() < currentFence) [[unlikely]] {
        WaitForSingleObject(fenceEvent, SYNC_TIMEOUT_MS);
    }

    fenceValue += FENCE_INCREMENT;
    return true;
}

void Renderer::ReleaseContextState() noexcept {
    if (d3d11Context) [[likely]] {
        d3d11Context->OMSetRenderTargets(0, nullptr, nullptr);
        d3d11Context->ClearState();
        d3d11Context->Flush();
    }
}

void Renderer::ReleaseGraphicsResources() noexcept {
    ReleaseD3DResourcesForResize();
    ReleaseImGuiRenderer();
    commandQueue.Reset();
    d3d12Device.Reset();
    d3d12SrvHeap.Reset();
    imguiD3D12RenderTargetFormat = DXGI_FORMAT_UNKNOWN;
    imguiD3D12BufferCount = 0;
    imguiD3D12CommandQueue = nullptr;
    fence.Reset();
    if (fenceEvent) {
        CloseHandle(fenceEvent);
        fenceEvent = nullptr;
    }
}

void Renderer::ReleaseD3DResourcesForResize() noexcept {
    // ImGui's pipeline and textures do not reference the back buffers, so they survive resizes; Init* resets them
    // only when the device, format, buffer count or queue changes.
    const RenderBackend backend = state.backend;
    if (backend == RenderBackend::D3D12) SignalAndWait();
    if (backend == RenderBackend::D3D11) ReleaseContextState();

    ReleaseRenderTargets();

    if (backend == RenderBackend::D3D11) {
        d3d11Context.Reset();
        d3d11Device.Reset();
    }

    swapChain.Reset();
    swapChain3.Reset();
    overlaySwapChain.store(nullptr, std::memory_order_release);

    state.backend = RenderBackend::Unknown;
    state.bufferCount = 0;
    state.needsInit = true;
}

void Renderer::ReleaseImGuiRenderer() noexcept {
    if (!state.imguiRendererReady) return;

    if (state.imguiBackend == RenderBackend::D3D12) {
        ImGui_ImplDX12_Shutdown();
        imguiD3D12RenderTargetFormat = DXGI_FORMAT_UNKNOWN;
        imguiD3D12BufferCount = 0;
        imguiD3D12CommandQueue = nullptr;
    } else {
        ImGui_ImplDX11_Shutdown();
        imguiD3D11Device = nullptr;
    }
    state.imguiRendererReady = false;
    state.imguiBackend = RenderBackend::Unknown;
}

void Renderer::AllocateD3D12SrvDescriptor(
    ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* outCpuHandle, D3D12_GPU_DESCRIPTOR_HANDLE* outGpuHandle
) {
    auto* renderer = static_cast<Renderer*>(info->UserData);
    UINT descriptorIndex = 0;
    if (renderer->d3d12FreeSrvDescriptorCount > 0) {
        descriptorIndex = renderer->d3d12FreeSrvDescriptors[--renderer->d3d12FreeSrvDescriptorCount];
    } else {
        descriptorIndex = renderer->d3d12NextSrvDescriptor++;
    }

    if (descriptorIndex >= D3D12_SRV_DESCRIPTOR_COUNT) [[unlikely]] {
        renderer->logger.Log("D3D12 ImGui SRV descriptor heap exhausted");
        descriptorIndex = D3D12_SRV_DESCRIPTOR_COUNT - 1;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle = renderer->d3d12SrvHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpuHandle = renderer->d3d12SrvHeap->GetGPUDescriptorHandleForHeapStart();
    cpuHandle.ptr += static_cast<SIZE_T>(descriptorIndex) * renderer->d3d12SrvDescriptorSize;
    gpuHandle.ptr += static_cast<UINT64>(descriptorIndex) * renderer->d3d12SrvDescriptorSize;
    *outCpuHandle = cpuHandle;
    *outGpuHandle = gpuHandle;
}

void Renderer::FreeD3D12SrvDescriptor(
    ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle, D3D12_GPU_DESCRIPTOR_HANDLE gpuHandle
) {
    (void)gpuHandle;
    auto* renderer = static_cast<Renderer*>(info->UserData);
    const D3D12_CPU_DESCRIPTOR_HANDLE start = renderer->d3d12SrvHeap->GetCPUDescriptorHandleForHeapStart();
    if (cpuHandle.ptr < start.ptr || renderer->d3d12SrvDescriptorSize == 0) return;

    const UINT descriptorIndex = static_cast<UINT>((cpuHandle.ptr - start.ptr) / renderer->d3d12SrvDescriptorSize);
    if (descriptorIndex < D3D12_SRV_DESCRIPTOR_COUNT &&
        renderer->d3d12FreeSrvDescriptorCount < D3D12_SRV_DESCRIPTOR_COUNT) {
        renderer->d3d12FreeSrvDescriptors[renderer->d3d12FreeSrvDescriptorCount++] = descriptorIndex;
    }
}

void Renderer::Cleanup() noexcept {
    std::lock_guard lock(hookMutex);
    if (CallbackPhaseOf(callbackState.load(std::memory_order_acquire)) == CallbackPhase::Unhooked) return;

    QuiesceCallbacks();
    UnhookSwapChain();
    UnhookFactory();
    CompleteUnhook();

    presentVtableEntry = nullptr;
    originalPresent = nullptr;
    resizeBuffersVtableEntry = nullptr;
    originalResizeBuffers = nullptr;
    resizeBuffers1VtableEntry = nullptr;
    originalResizeBuffers1 = nullptr;
    DestroyDirectEntry(directPresent);
    DestroyDirectEntry(directResizeBuffers);
    DestroyDirectEntry(directResizeBuffers1);
    swapChainHooked = false;
    createSwapChainAddress = 0;
    createSwapChainForHwndAddress = 0;

    ReleaseGraphicsResources();
    {
        const std::scoped_lock queueLock(swapChainQueueMutex);
        swapChainQueues = {};
    }

    if (state.imguiContextReady) [[likely]] {
        Gui::Get().Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        state.imguiContextReady = false;
        windowHandle = nullptr;
    }

    state = {};
}

IDXGISwapChain* Renderer::CreateDummySwapChain() {
    // Build a throwaway swap chain so we can read the DXGI vtable once and hook
    // the game's real swap chain later.
    static HWND dummyWindow = []() {
        WNDCLASSEX wc{sizeof(WNDCLASSEX),
                      CS_CLASSDC,
                      DefWindowProc,
                      0,
                      0,
                      GetModuleHandle(nullptr),
                      nullptr,
                      nullptr,
                      nullptr,
                      nullptr,
                      TEXT("DX"),
                      nullptr};
        RegisterClassEx(&wc);
        return CreateWindowEx(
            0, wc.lpszClassName, nullptr, WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, wc.hInstance, nullptr
        );
    }();

    if (!dummyWindow) {
        logger.Log("Failed to create dummy window (error: %lu)", GetLastError());
        return nullptr;
    }

    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 1;
    desc.OutputWindow = dummyWindow;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL featureLevel = D3D_FEATURE_LEVEL_11_0;

    ComPtr<IDXGISwapChain> swapChainResult;
    ComPtr<ID3D11Device> device;

    const HRESULT result = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &featureLevel, 1, D3D11_SDK_VERSION, &desc, &swapChainResult,
        &device, nullptr, nullptr
    );

    if (FAILED(result) || !swapChainResult) {
        logger.Log("D3D11CreateDeviceAndSwapChain failed: 0x%08X", result);
        return nullptr;
    }

    return swapChainResult.Detach();
}

bool Renderer::HookSwapChain(IDXGISwapChain* dummySwapChain) {
    ComPtr<IDXGISwapChain> ownedSwapChain;
    ownedSwapChain.Attach(dummySwapChain);

    auto* vmt = *reinterpret_cast<uintptr_t**>(dummySwapChain);
    presentVtableEntry = &vmt[VMT_PRESENT_OFFSET];
    if (!PlaceVtableHook(presentVtableEntry, static_cast<Present>(&HookOnPresent), originalPresent)) {
        return false;
    }

    resizeBuffersVtableEntry = &vmt[VMT_RESIZE_BUFFERS_OFFSET];
    if (!PlaceVtableHook(
            resizeBuffersVtableEntry, static_cast<ResizeBuffers>(&HookOnResizeBuffers), originalResizeBuffers
        )) {
        return false;
    }

    ComPtr<IDXGISwapChain3> swapChain3Dummy;
    if (SUCCEEDED(dummySwapChain->QueryInterface(IID_PPV_ARGS(&swapChain3Dummy))) && swapChain3Dummy) {
        auto* swapChain3Vmt = *reinterpret_cast<uintptr_t**>(swapChain3Dummy.Get());
        resizeBuffers1VtableEntry = &swapChain3Vmt[VMT_RESIZE_BUFFERS1_OFFSET];
        if (!PlaceVtableHook(
                resizeBuffers1VtableEntry, static_cast<ResizeBuffers1>(&HookOnResizeBuffers1), originalResizeBuffers1
            )) {
            logger.Log("ResizeBuffers1 hook failed; continuing with Present and ResizeBuffers hooks");
        }
    }

    directPresent = CreateDirectEntry(originalPresent);
    directResizeBuffers = CreateDirectEntry(originalResizeBuffers);
    directResizeBuffers1 = CreateDirectEntry(originalResizeBuffers1);
    return true;
}

void Renderer::UnhookSwapChain() noexcept {
    RemoveVtableHook(presentVtableEntry, static_cast<Present>(&HookOnPresent), originalPresent);
    RemoveVtableHook(resizeBuffersVtableEntry, static_cast<ResizeBuffers>(&HookOnResizeBuffers), originalResizeBuffers);
    RemoveVtableHook(
        resizeBuffers1VtableEntry, static_cast<ResizeBuffers1>(&HookOnResizeBuffers1), originalResizeBuffers1
    );
}

bool Renderer::HookFactory() {
    if (createSwapChainAddress || createSwapChainForHwndAddress) return true;

    ComPtr<IDXGIFactory2> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory) {
        logger.Log("CreateDXGIFactory1 failed: 0x%08X", hr);
        return false;
    }

    auto* vmt = *reinterpret_cast<uintptr_t**>(factory.Get());
    bool hooked = false;
    auto hook = [&](uintptr_t address, uintptr_t detour, uintptr_t* outReturn, uintptr_t* outAddress,
                    const char* name) {
        if (MemoryUtils::PlaceHook(address, detour, outReturn)) {
            *outAddress = address;
            hooked = true;
            return;
        }
        logger.Log("Failed to hook %s", name);
    };

    hook(
        vmt[VMT_CREATE_SWAP_CHAIN_OFFSET], (uintptr_t)&HookOnCreateSwapChain, &createSwapChainReturnAddress,
        &createSwapChainAddress, "DXGI CreateSwapChain"
    );
    hook(
        vmt[VMT_CREATE_SWAP_CHAIN_FOR_HWND_OFFSET], (uintptr_t)&HookOnCreateSwapChainForHwnd,
        &createSwapChainForHwndReturnAddress, &createSwapChainForHwndAddress, "DXGI CreateSwapChainForHwnd"
    );
    return hooked;
}

void Renderer::UnhookFactory() noexcept {
    if (createSwapChainAddress) MemoryUtils::Unhook(createSwapChainAddress);
    if (createSwapChainForHwndAddress) MemoryUtils::Unhook(createSwapChainForHwndAddress);

    createSwapChainReturnAddress = 0;
    createSwapChainForHwndReturnAddress = 0;
}
