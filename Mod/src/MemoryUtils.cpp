#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <unordered_map>

#include "Logger.h"
#include "MemoryUtils.h"

namespace {
    constexpr unsigned char NOP_INSTRUCTION = 0x90;
    constexpr size_t MAX_ASM_BYTES = 30;
    constexpr size_t ABS_JUMP_SIZE = 14;
    constexpr size_t REL_JUMP_SIZE = 5;
    constexpr size_t TRAMPOLINE_BUFFER_SIZE = ABS_JUMP_SIZE * 3;
    constexpr size_t PROTECTION_BUFFER = ABS_JUMP_SIZE;
    constexpr size_t MEMORY_RANGE_32BIT = 0x7fffffff;
    constexpr size_t ALLOCATION_INCREMENT = 65536;
    constexpr size_t ABS_JUMP_HEADER_SIZE = 6;

    static constexpr uint8_t ABS_JUMP_HEADER[ABS_JUMP_HEADER_SIZE] = {0xff, 0x25, 0x00, 0x00, 0x00, 0x00};

    Logger logger{"MemoryUtils"};

    struct HookRecord {
        std::array<uint8_t, MAX_ASM_BYTES> originalBytes{};
        size_t originalBytesSize = 0;
        uintptr_t trampolineBase = 0;
    };

    std::unordered_map<uintptr_t, HookRecord>& Hooks() {
        static std::unordered_map<uintptr_t, HookRecord> hooks;
        return hooks;
    }

    template <typename T> [[nodiscard]] T* Ptr(uintptr_t address) noexcept {
        return std::bit_cast<T*>(address);
    }

    class ScopedPageProtection {
    public:
        ScopedPageProtection(uintptr_t address, size_t size) noexcept : address(address), size(size) {
            active = VirtualProtect(Ptr<void>(address), size, PAGE_EXECUTE_READWRITE, &oldProtection) != 0;
        }

        ~ScopedPageProtection() noexcept {
            if (!active) return;
            DWORD dummy = 0;
            VirtualProtect(Ptr<void>(address), size, oldProtection, &dummy);
        }

        [[nodiscard]] bool IsActive() const noexcept { return active; }

        ScopedPageProtection(const ScopedPageProtection&) = delete;
        ScopedPageProtection& operator=(const ScopedPageProtection&) = delete;

    private:
        uintptr_t address = 0;
        size_t size = 0;
        DWORD oldProtection = 0;
        bool active = false;
    };

    static bool FlushCode(uintptr_t address, size_t size) noexcept {
        return FlushInstructionCache(GetCurrentProcess(), Ptr<const void>(address), size) != 0;
    }

    template <typename T> static inline bool SafeReadMemory(uintptr_t address, T& output) noexcept {
        __try {
            output = *Ptr<const T>(address);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    template <size_t N> static inline bool SafeReadMemoryArray(uintptr_t address, uint8_t (&output)[N]) noexcept {
        __try {
            std::memcpy(output, Ptr<const void>(address), N);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // Static analyzers such as UEVR decode a hooked function by following its branches to find references in its
    // body. A never-taken `cmp rsp, 0; je` keeps the relocated original instructions reachable for them; clobbering
    // flags is safe because hooks are only placed at function entries.
    static void WriteDecoderPath(uintptr_t stub, uintptr_t originalInstructions) noexcept {
        constexpr uint8_t CMP_RSP_ZERO_JE[] = {0x48, 0x83, 0xFC, 0x00, 0x0F, 0x84};
        const auto rel = static_cast<int32_t>(originalInstructions - (stub + sizeof(CMP_RSP_ZERO_JE) + sizeof(int32_t)));
        std::memcpy(Ptr<void>(stub), CMP_RSP_ZERO_JE, sizeof(CMP_RSP_ZERO_JE));
        std::memcpy(Ptr<void>(stub + sizeof(CMP_RSP_ZERO_JE)), &rel, sizeof(rel));
    }

    static bool IsAbsoluteJumpStub(const uint8_t* code, size_t size) noexcept {
        return size >= ABS_JUMP_HEADER_SIZE && std::memcmp(code, ABS_JUMP_HEADER, ABS_JUMP_HEADER_SIZE) == 0;
    }

    struct InstructionInfo {
        size_t length = 0;
        size_t ripRelativeDispOffset = 0;
        uint8_t opcode = 0;
        bool ripRelative = false;
        bool twoByteOpcode = false;
    };

    static InstructionInfo DecodeInstruction(const uint8_t* code, size_t maxLength) {
        InstructionInfo info;
        if (maxLength < 1) return info;

        size_t offset = 0;
        maxLength = (std::min)(maxLength, size_t{15});
        bool rexW = false;
        bool hasRex = false;
        bool operandSize16 = false;

        while (offset < maxLength) {
            uint8_t byte = code[offset];

            if (byte >= 0x40 && byte <= 0x4F) {
                if (hasRex) return {};
                hasRex = true;
                rexW = (byte & 8) != 0;
                offset++;
            } else if (byte == 0x66) {
                if (hasRex) return {};
                operandSize16 = true;
                offset++;
            } else if (byte == 0x67) {
                return {}; // Address-size overrides need a different displacement interpretation.
            } else if (
                byte == 0xF0 || byte == 0xF2 || byte == 0xF3 || byte == 0x26 || byte == 0x2E || byte == 0x36 ||
                byte == 0x3E || byte == 0x64 || byte == 0x65
            ) {
                if (hasRex) return {};
                offset++;
            } else {
                break;
            }
        }

        if (offset >= maxLength) return info;

        info.opcode = code[offset++];
        bool hasModRM = false;
        uint8_t immSize = 0;
        const uint8_t operandImmediateSize = operandSize16 && !rexW ? 2 : 4;

        if (info.opcode == 0x0F) {
            if (offset >= maxLength) return info;
            info.twoByteOpcode = true;
            info.opcode = code[offset++];

            if ((info.opcode >= 0x10 && info.opcode <= 0x17) || (info.opcode >= 0x28 && info.opcode <= 0x2F) ||
                (info.opcode >= 0x40 && info.opcode <= 0x76) || info.opcode == 0xAE || info.opcode == 0xAF ||
                (info.opcode >= 0xB0 && info.opcode <= 0xB7) || (info.opcode >= 0xC2 && info.opcode <= 0xC6) ||
                info.opcode == 0x1E || info.opcode == 0x1F || (info.opcode >= 0xBA && info.opcode <= 0xBF)) {
                hasModRM = true;
                if ((info.opcode >= 0x70 && info.opcode <= 0x73) || info.opcode == 0xBA || info.opcode == 0xC2 ||
                    (info.opcode >= 0xC4 && info.opcode <= 0xC6))
                    immSize = 1;
            } else {
                return {}; // Unknown instruction families must not be treated as one-byte instructions.
            }
        } else {
            const uint8_t opcode = info.opcode;
            if (operandSize16 && rexW && (opcode == 0x68 || opcode == 0xC2)) return {};
            if ((opcode >= 0x00 && opcode <= 0x03) || (opcode >= 0x08 && opcode <= 0x0B) ||
                (opcode >= 0x10 && opcode <= 0x13) || (opcode >= 0x18 && opcode <= 0x1B) ||
                (opcode >= 0x20 && opcode <= 0x23) || (opcode >= 0x28 && opcode <= 0x2B) ||
                (opcode >= 0x30 && opcode <= 0x33) || (opcode >= 0x38 && opcode <= 0x3B) || opcode == 0x63 ||
                opcode == 0x69 || opcode == 0x6B || ((opcode >= 0x80 && opcode <= 0x8F) && opcode != 0x82) ||
                opcode == 0xC0 || opcode == 0xC1 || opcode == 0xC6 || opcode == 0xC7 || opcode == 0xD0 ||
                opcode == 0xD1 || opcode == 0xD2 || opcode == 0xD3 || opcode == 0xF6 || opcode == 0xF7 ||
                opcode == 0xFE || opcode == 0xFF) {
                hasModRM = true;
            }

            if (opcode == 0x6A || opcode == 0x6B || opcode == 0xA8 || opcode == 0x80 || opcode == 0x83 ||
                opcode == 0xC6 || opcode == 0xC0 || opcode == 0xC1 || (opcode <= 0x3C && (opcode & 7) == 4) ||
                (opcode >= 0xB0 && opcode <= 0xB7)) {
                immSize = 1;
            } else if (
                opcode == 0x81 || opcode == 0x69 || opcode == 0xC7 || opcode == 0xA9 ||
                (opcode <= 0x3D && (opcode & 7) == 5)
            ) {
                immSize = operandImmediateSize;
            } else if (opcode == 0x68) {
                immSize = operandSize16 ? 2 : 4;
            } else if (opcode == 0xE8 || opcode == 0xE9) {
                immSize = 4;
            } else if (opcode == 0xA0 || opcode == 0xA1 || opcode == 0xA2 || opcode == 0xA3) {
                immSize = 8;
            } else if (opcode >= 0xB8 && opcode <= 0xBF) {
                immSize = rexW ? 8 : operandImmediateSize;
            } else if (opcode == 0xC2) {
                immSize = 2;
            }
            if (!hasModRM && !immSize &&
                !((opcode >= 0x50 && opcode <= 0x5F) || (opcode >= 0x90 && opcode <= 0x99) || opcode == 0x9C ||
                  opcode == 0x9D || opcode == 0xC3 || opcode == 0xC9 || opcode == 0xFC || opcode == 0xFD))
                return {};
        }

        if (hasModRM) {
            if (offset >= maxLength) return info;
            uint8_t modrm = code[offset++];
            uint8_t mod = (modrm >> 6) & 0x03;
            uint8_t rm = modrm & 0x07;
            if (!info.twoByteOpcode && (info.opcode == 0xF6 || info.opcode == 0xF7)) {
                const auto group = (modrm >> 3) & 7;
                if (group == 1) return {};
                if (group == 0) immSize = info.opcode == 0xF6 ? 1 : operandImmediateSize;
            }
            if (!info.twoByteOpcode && info.opcode == 0x8F && (modrm & 0x38) != 0) return {};

            if (mod != 0x03 && rm == 0x04) {
                if (offset >= maxLength) return info;
                uint8_t sib = code[offset++];
                uint8_t base = sib & 0x07;
                if (mod == 0x00 && base == 0x05) {
                    offset += 4;
                }
            } else if (mod == 0x00 && rm == 0x05) {
                info.ripRelative = true;
                info.ripRelativeDispOffset = offset;
                offset += 4;
            }

            if (mod == 0x01) {
                offset += 1;
            } else if (mod == 0x02) {
                offset += 4;
            }
        }

        offset += immSize;
        if (offset > maxLength) return {};
        info.length = offset;
        return info;
    }

    static size_t CalculateRequiredAsmClearance(uintptr_t address, size_t minimumClearance) {
        uint8_t buffer[MAX_ASM_BYTES];
        if (!SafeReadMemoryArray(address, buffer)) return 0;

        if (IsAbsoluteJumpStub(buffer, sizeof(buffer))) {
            return ABS_JUMP_SIZE;
        }

        for (size_t byteCount = 0; byteCount < MAX_ASM_BYTES;) {
            const auto instruction = DecodeInstruction(&buffer[byteCount], MAX_ASM_BYTES - byteCount);
            if (!instruction.length) return 0;
            byteCount += instruction.length;
            if (!instruction.twoByteOpcode && (instruction.opcode == 0xC3 || instruction.opcode == 0xC2) &&
                byteCount < minimumClearance)
                return 0;
            if (byteCount >= minimumClearance) return byteCount;
        }
        return 0;
    }

    static bool PlaceJump(uintptr_t address, uintptr_t destination, bool absolute, size_t clearance) {
        const size_t jumpSize = absolute ? ABS_JUMP_SIZE : REL_JUMP_SIZE;
        if (!address || clearance < jumpSize) return false;

        int32_t offset = 0;
        if (!absolute) {
            int64_t rel64 = static_cast<int64_t>(destination) - static_cast<int64_t>(address + REL_JUMP_SIZE);
            if (rel64 < std::numeric_limits<int32_t>::min() || rel64 > std::numeric_limits<int32_t>::max()) {
                logger.Log("Near jump target out of 32-bit range at 0x%llx", address);
                return false;
            }
            offset = static_cast<int32_t>(rel64);
        }

        ScopedPageProtection protection(address, clearance);
        if (!protection.IsActive()) {
            logger.Log("Failed to make code page writable at 0x%llx", address);
            return false;
        }

        auto* ptr = Ptr<uint8_t>(address);

        if (absolute) {
            std::memcpy(ptr, ABS_JUMP_HEADER, ABS_JUMP_HEADER_SIZE);
            std::memcpy(ptr + ABS_JUMP_HEADER_SIZE, &destination, sizeof(destination));
            std::memset(ptr + ABS_JUMP_SIZE, NOP_INSTRUCTION, clearance - ABS_JUMP_SIZE);
        } else {
            ptr[0] = 0xe9;
            std::memcpy(ptr + 1, &offset, sizeof(offset));
            std::memset(ptr + REL_JUMP_SIZE, NOP_INSTRUCTION, clearance - REL_JUMP_SIZE);
        }

        FlushCode(address, clearance);
        return true;
    }

    static uintptr_t AllocateMemoryWithin32BitRange(size_t numBytes, uintptr_t origin) {
        uintptr_t lowerBound = origin > MEMORY_RANGE_32BIT ? origin - MEMORY_RANGE_32BIT : 0;
        uintptr_t higherBound =
            (origin <= UINTPTR_MAX - MEMORY_RANGE_32BIT) ? origin + MEMORY_RANGE_32BIT : UINTPTR_MAX;

        SYSTEM_INFO si;
        GetSystemInfo(&si);
        size_t alignedSize = (numBytes + si.dwPageSize - 1) & ~(static_cast<unsigned long long>(si.dwPageSize) - 1);

        for (uintptr_t i = lowerBound; i < higherBound; i += ALLOCATION_INCREMENT) {
            if (auto* allocation =
                    VirtualAlloc(Ptr<void>(i), alignedSize, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)) {
                const auto addr = std::bit_cast<uintptr_t>(allocation);
                if (addr >= lowerBound && addr <= higherBound) {
                    std::memset(allocation, NOP_INSTRUCTION, numBytes);
                    return addr;
                }
                VirtualFree(allocation, 0, MEM_RELEASE);
            }
        }
        return 0;
    }

    static bool FixupRelativeOffsets(uintptr_t trampolineAddr, uintptr_t originalAddr, size_t size) {
        auto* code = Ptr<uint8_t>(trampolineAddr);

        for (size_t pos = 0; pos < size;) {
            if (IsAbsoluteJumpStub(code + pos, size - pos)) {
                pos += ABS_JUMP_SIZE;
                continue;
            }

            InstructionInfo instr = DecodeInstruction(code + pos, size - pos);
            size_t instrLen = instr.length;
            if (instrLen == 0) {
                logger.Log("Failed to decode instruction at trampoline+0x%llx", pos);
                return false;
            }

            if (!instr.twoByteOpcode && (instr.opcode == 0xE9 || instr.opcode == 0xE8)) {
                auto* rel = reinterpret_cast<int32_t*>(code + pos + instrLen - sizeof(int32_t));
                uintptr_t target = (originalAddr + pos + instrLen) + static_cast<int64_t>(*rel);
                if (target >= originalAddr && target < originalAddr + size)
                    target = trampolineAddr + (target - originalAddr);
                int64_t newRel = static_cast<int64_t>(target) - static_cast<int64_t>(trampolineAddr + pos + instrLen);
                if (newRel >= std::numeric_limits<int32_t>::min() && newRel <= std::numeric_limits<int32_t>::max()) {
                    *rel = static_cast<int32_t>(newRel);
                } else {
                    logger.Log("Relative offset fixup out of 32-bit range at trampoline+0x%llx", pos);
                    return false;
                }
            } else if (instr.ripRelative) {
                auto* disp = reinterpret_cast<int32_t*>(code + pos + instr.ripRelativeDispOffset);
                uintptr_t target = (originalAddr + pos + instrLen) + static_cast<int64_t>(*disp);
                int64_t newDisp = static_cast<int64_t>(target) - static_cast<int64_t>(trampolineAddr + pos + instrLen);
                if (newDisp >= std::numeric_limits<int32_t>::min() && newDisp <= std::numeric_limits<int32_t>::max()) {
                    *disp = static_cast<int32_t>(newDisp);
                } else {
                    logger.Log("RIP-relative fixup out of 32-bit range at trampoline+0x%llx", pos);
                    return false;
                }
            }

            pos += instrLen;
        }
        return true;
    }

    // The loaded image is no use here: hooks have already changed it, and LoadLibraryEx returns that same image even
    // when asked for a data file.
    static bool ReadFromModuleFile(HMODULE module, uintptr_t rva, std::array<uint8_t, MAX_ASM_BYTES>& output) {
        const auto base = std::bit_cast<uintptr_t>(module);
        const auto* headers = Ptr<const IMAGE_NT_HEADERS>(base + Ptr<const IMAGE_DOS_HEADER>(base)->e_lfanew);
        const auto* sections = IMAGE_FIRST_SECTION(headers);
        const auto* section =
            std::find_if(sections, sections + headers->FileHeader.NumberOfSections, [&](const auto& s) {
                return rva >= s.VirtualAddress && rva + output.size() <= uintptr_t{s.VirtualAddress} + s.SizeOfRawData;
            });
        if (section == sections + headers->FileHeader.NumberOfSections) return false;

        wchar_t path[MAX_PATH]{};
        const DWORD pathLength = GetModuleFileNameW(module, path, MAX_PATH);
        if (pathLength == 0 || pathLength == MAX_PATH) return false;
        const HANDLE file =
            CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;

        OVERLAPPED position{};
        position.Offset = static_cast<DWORD>(rva - section->VirtualAddress + section->PointerToRawData);
        DWORD read = 0;
        const bool complete =
            ReadFile(file, output.data(), static_cast<DWORD>(output.size()), &read, &position) && read == output.size();
        CloseHandle(file);
        return complete;
    }

} // namespace

namespace MemoryUtils {
    bool PlaceHook(uintptr_t addressToHook, uintptr_t destinationAddress, uintptr_t* returnAddress) {
        if (!addressToHook || !destinationAddress || !returnAddress) {
            if (returnAddress) *returnAddress = 0;
            return false;
        }

        auto& hooks = Hooks();
        *returnAddress = 0;
        if (hooks.contains(addressToHook)) {
            logger.Log("Hook already installed at 0x%llx", addressToHook);
            return false;
        }

        size_t clearance = CalculateRequiredAsmClearance(addressToHook, REL_JUMP_SIZE);
        if (clearance < REL_JUMP_SIZE) {
            logger.Log("Failed to calculate hook clearance at 0x%llx", addressToHook);
            return false;
        }

        size_t trampolineSize = TRAMPOLINE_BUFFER_SIZE + clearance + PROTECTION_BUFFER;

        uintptr_t trampoline = AllocateMemoryWithin32BitRange(trampolineSize, addressToHook);
        if (!trampoline) {
            logger.Log("Failed to allocate trampoline memory");
            return false;
        }

        uintptr_t originalInstructions = trampoline + ABS_JUMP_SIZE + PROTECTION_BUFFER;
        std::memcpy(Ptr<void>(originalInstructions), Ptr<const void>(addressToHook), clearance);

        HookRecord hookInfo;
        hookInfo.originalBytesSize = clearance;
        hookInfo.trampolineBase = trampoline;
        std::memcpy(hookInfo.originalBytes.data(), Ptr<const void>(originalInstructions), clearance);
        WriteDecoderPath(trampoline, originalInstructions);

        if (!PlaceJump(trampoline + PROTECTION_BUFFER, destinationAddress, true, ABS_JUMP_SIZE) ||
            !PlaceJump(
                trampoline + trampolineSize - ABS_JUMP_SIZE, addressToHook + clearance, true, ABS_JUMP_SIZE
            )) {
            VirtualFree(Ptr<void>(trampoline), 0, MEM_RELEASE);
            return false;
        }

        uintptr_t resolvedReturnAddress = 0;
        uintptr_t absoluteJumpTarget = 0;
        uint8_t firstByte = 0;
        uint8_t jumpStub[ABS_JUMP_HEADER_SIZE];
        if (!SafeReadMemory(originalInstructions, firstByte)) {
            VirtualFree(Ptr<void>(trampoline), 0, MEM_RELEASE);
            return false;
        }

        if (SafeReadMemoryArray(originalInstructions, jumpStub) && IsAbsoluteJumpStub(jumpStub, sizeof(jumpStub)) &&
            SafeReadMemory(originalInstructions + ABS_JUMP_HEADER_SIZE, absoluteJumpTarget) && absoluteJumpTarget) {
            resolvedReturnAddress = absoluteJumpTarget;
        } else if (firstByte == 0xE9) {
            int32_t rel = 0;
            if (!SafeReadMemory(originalInstructions + 1, rel)) {
                VirtualFree(Ptr<void>(trampoline), 0, MEM_RELEASE);
                return false;
            }
            resolvedReturnAddress = (addressToHook + REL_JUMP_SIZE) + static_cast<int64_t>(rel);
        } else {
            if (!FixupRelativeOffsets(originalInstructions, addressToHook, clearance) ||
                !FlushCode(originalInstructions, clearance)) {
                VirtualFree(Ptr<void>(trampoline), 0, MEM_RELEASE);
                return false;
            }
            resolvedReturnAddress = originalInstructions;
        }

        hooks.emplace(addressToHook, hookInfo);
        *returnAddress = resolvedReturnAddress;

        if (!PlaceJump(addressToHook, trampoline, false, clearance)) {
            *returnAddress = 0;
            hooks.erase(addressToHook);
            VirtualFree(Ptr<void>(trampoline), 0, MEM_RELEASE);
            return false;
        }

        return true;
    }

    void Unhook(uintptr_t hookedAddress) {
        auto& hooks = Hooks();
        auto it = hooks.find(hookedAddress);
        if (it == hooks.end()) return;

        auto& hookInfo = it->second;

        uint8_t firstByte = 0;
        int32_t jumpOffset = 0;
        if (!SafeReadMemory(hookedAddress, firstByte) || firstByte != 0xE9 ||
            !SafeReadMemory(hookedAddress + 1, jumpOffset)) {
            return;
        }

        const uintptr_t jumpTarget = hookedAddress + REL_JUMP_SIZE + jumpOffset;
        if (jumpTarget != hookInfo.trampolineBase) return;

        {
            ScopedPageProtection protection(hookedAddress, hookInfo.originalBytesSize);
            if (!protection.IsActive()) return;

            std::memcpy(Ptr<void>(hookedAddress), hookInfo.originalBytes.data(), hookInfo.originalBytesSize);
            FlushCode(hookedAddress, hookInfo.originalBytesSize);
        }

        VirtualFree(Ptr<void>(hookInfo.trampolineBase), 0, MEM_RELEASE);

        hooks.erase(it);
    }

    uintptr_t CreateUnhookedEntry(uintptr_t function) {
        HMODULE module = nullptr;
        if (!function || !GetModuleHandleExW(
                             GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             Ptr<const wchar_t>(function), &module
                         ))
            return 0;

        std::array<uint8_t, MAX_ASM_BYTES> pristine{};
        if (!ReadFromModuleFile(module, function - std::bit_cast<uintptr_t>(module), pristine)) return 0;

        // Hooks overwrite up to an absolute jump, so the entry has to rejoin the function past that.
        const size_t clearance =
            CalculateRequiredAsmClearance(std::bit_cast<uintptr_t>(pristine.data()), ABS_JUMP_SIZE);
        if (!clearance) return 0;
        const uintptr_t entry = AllocateMemoryWithin32BitRange(clearance + ABS_JUMP_SIZE, function);
        if (!entry) return 0;
        std::memcpy(Ptr<void>(entry), pristine.data(), clearance);

        if (!FixupRelativeOffsets(entry, function, clearance) ||
            !PlaceJump(entry + clearance, function + clearance, true, ABS_JUMP_SIZE) || !FlushCode(entry, clearance)) {
            DestroyUnhookedEntry(entry);
            return 0;
        }
        return entry;
    }

    void DestroyUnhookedEntry(uintptr_t entry) noexcept {
        if (entry) VirtualFree(Ptr<void>(entry), 0, MEM_RELEASE);
    }

}
