#include "shell_win.h"
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdio.h>
#include <string.h>

static uint32_t path_of(IFileDialog *d, wchar_t *out, uint32_t cap) {
    IShellItem *item = NULL;
    wchar_t *path = NULL;
    uint32_t n = 0;
    if (FAILED(IFileDialog_GetResult(d, &item))) return 0;
    if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path))) {
        size_t len = wcslen(path);
        if (len < cap) { memcpy(out, path, (len + 1) * sizeof *path); n = (uint32_t)len; }
        CoTaskMemFree(path);
    }
    IShellItem_Release(item);
    return n;
}

uint32_t hs_pick(uint64_t owner, uint32_t kind, const wchar_t *title, const wchar_t *name, const wchar_t *what, const wchar_t *ext, wchar_t *out, size_t cap) {
    bool save = kind == HS_SAVE;
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 0;
    IFileDialog *d = NULL;
    uint32_t n = 0;
    if (SUCCEEDED(CoCreateInstance(save ? &CLSID_FileSaveDialog : &CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileDialog, (void **)&d))) {
        FILEOPENDIALOGOPTIONS o = 0;
        IFileDialog_GetOptions(d, &o);
        IFileDialog_SetOptions(d, o | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | (kind == HS_FOLDER ? FOS_PICKFOLDERS : 0));
        IFileDialog_SetTitle(d, title);
        if (*name) IFileDialog_SetFileName(d, name);
        if (*ext) {
            wchar_t spec[64];
            wsprintfW(spec, L"*.%.32s", ext);
            COMDLG_FILTERSPEC type = { what, spec };
            IFileDialog_SetFileTypes(d, 1, &type);
            IFileDialog_SetDefaultExtension(d, ext);
        }
        if (SUCCEEDED(IFileDialog_Show(d, (HWND)(uintptr_t)owner))) n = path_of(d, out, (uint32_t)cap);
        IFileDialog_Release(d);
    }
    CoUninitialize();
    return n;
}

uint32_t hs_link(uint32_t place, const wchar_t *name, const wchar_t *exe, const wchar_t *dir, const wchar_t *about, wchar_t *out, size_t cap) {
    wchar_t *folder = NULL;
    if (FAILED(SHGetKnownFolderPath(place == HS_DESKTOP ? &FOLDERID_Desktop : &FOLDERID_Programs, KF_FLAG_CREATE, NULL, &folder))) return 0;
    int len = swprintf(out, cap, L"%ls\\%ls", folder, name);
    CoTaskMemFree(folder);
    if (len < 0) return 0;
    if (!*exe) return (uint32_t)len;

    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED))) return 0;
    IShellLinkW *link = NULL;
    IPersistFile *file = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&link);
    if (SUCCEEDED(hr)) {
        IShellLinkW_SetPath(link, exe);
        IShellLinkW_SetWorkingDirectory(link, dir);
        IShellLinkW_SetDescription(link, about);
        IShellLinkW_SetIconLocation(link, exe, 0);
        hr = IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&file);
        if (SUCCEEDED(hr)) { hr = IPersistFile_Save(file, out, TRUE); IPersistFile_Release(file); }
        IShellLinkW_Release(link);
    }
    CoUninitialize();
    return SUCCEEDED(hr) ? (uint32_t)len : 0;
}

// Finishes a read or a write, or gives it up when the time is over.
static bool settle(HANDLE pipe, BOOL now, OVERLAPPED *o, ULONGLONG until, DWORD *n) {
    if (!now && GetLastError() != ERROR_IO_PENDING) return false;
    ULONGLONG t = GetTickCount64();
    if (GetOverlappedResultEx(pipe, o, n, t < until ? (DWORD)(until - t) : 0, FALSE)) return true;
    CancelIoEx(pipe, o);
    GetOverlappedResult(pipe, o, n, TRUE);
    return false;
}

uint32_t hs_ask(const wchar_t *name, const uint8_t *say, size_t len, uint8_t *out, size_t cap, uint32_t ms) {
    ULONGLONG until = GetTickCount64() + ms;
    HANDLE pipe;
    // The mod has no pipe open for a moment after each answer.
    for (int i = 0; (pipe = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL)) == INVALID_HANDLE_VALUE; i++) {
        if (i == 5) return 0;
        Sleep(10);
    }
    OVERLAPPED o = { .hEvent = CreateEventW(NULL, TRUE, FALSE, NULL) };
    DWORD n = 0, got = 0;
    bool ended = false;
    bool ok = settle(pipe, WriteFile(pipe, say, (DWORD)len, NULL, &o), &o, until, &n) && n == len;
    while (ok && !ended && got < cap) {
        o.Offset = o.OffsetHigh = 0;
        ok = settle(pipe, ReadFile(pipe, out + got, (DWORD)(cap - got), NULL, &o), &o, until, &n) && n > 0;
        if (!ok) break;
        ended = memchr(out + got, '\n', n) != NULL;
        got += n;
    }
    CloseHandle(o.hEvent);
    CloseHandle(pipe);
    return ended ? got : 0;
}

uint64_t hs_first(const wchar_t *name) {
    HANDLE pipe = CreateNamedPipeW(name, PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 0, 4096, 0, NULL);
    return pipe == INVALID_HANDLE_VALUE ? 0 : (uint64_t)(uintptr_t)pipe;
}

uint32_t hs_hear(uint64_t pipe, uint8_t *out, size_t cap) {
    HANDLE h = (HANDLE)(uintptr_t)pipe;
    DWORD got = 0, n = 0;
    if (ConnectNamedPipe(h, NULL) || GetLastError() == ERROR_PIPE_CONNECTED)
        while (got < cap && !memchr(out, '\n', got) && ReadFile(h, out + got, (DWORD)(cap - got), &n, NULL) && n) got += n;
    else Sleep(500);
    DisconnectNamedPipe(h);
    return got;
}

uint32_t hs_tell(const wchar_t *name, const uint8_t *say, size_t len) {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 4 && pipe == INVALID_HANDLE_VALUE; i++) {
        pipe = CreateFileW(name, GENERIC_WRITE | FILE_READ_ATTRIBUTES, 0, NULL, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
        if (pipe == INVALID_HANDLE_VALUE && (GetLastError() != ERROR_PIPE_BUSY || !WaitNamedPipeW(name, 1000))) return 0;
    }
    if (pipe == INVALID_HANDLE_VALUE) return 0;
    // Otherwise Windows would only make the other launcher's button blink.
    ULONG pid = 0;
    if (GetNamedPipeServerProcessId(pipe, &pid)) AllowSetForegroundWindow(pid);
    DWORD n = 0;
    BOOL ok = WriteFile(pipe, say, (DWORD)len, &n, NULL) && n == len;
    CloseHandle(pipe);
    return ok != 0;
}

uint32_t hs_wine(uint8_t *out, size_t cap) {
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    const char *(*version)(void) = (const char *(*)(void))GetProcAddress(nt, "wine_get_version");
    void (*host)(const char **, const char **) = (void (*)(const char **, const char **))GetProcAddress(nt, "wine_get_host_version");
    const char *system = "", *release = "";
    if (!version) return 0;
    if (host) host(&system, &release);
    int n = snprintf((char *)out, cap, "Wine %s, %s %s", version(), system, release);
    return n > 0 && (size_t)n < cap ? (uint32_t)n : 0;
}

// Windows looks beside the program for its DLLs first, and this one is opened from Downloads or from
// a game folder, where the dwmapi.dll or version.dll of another mod would get in. d3d11.dll would still
// take a dxgi.dll from there, if this didn't ask for the real one before.
#pragma comment(linker, "/include:__imp_CreateDXGIFactory1")
extern uintptr_t __security_cookie;
const IMAGE_LOAD_CONFIG_DIRECTORY64 _load_config_used = { .Size = sizeof _load_config_used, .DependentLoadFlags = LOAD_LIBRARY_SEARCH_SYSTEM32, .SecurityCookie = (ULONGLONG)&__security_cookie };

// Microsoft's linker puts these two sections of its C runtime in .rdata. The one Blood uses, lld, leaves them loose,
// and several antiviruses take the program for a trojan over them. .tls stays: merged by lld, the program doesn't start.
#pragma comment(linker, "/merge:_RDATA=.rdata /merge:.ltfsmap=.rdata")
