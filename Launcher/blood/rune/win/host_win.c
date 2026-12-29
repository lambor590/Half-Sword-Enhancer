#include "rune_win.h"
#include "access_win.h"
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <dwmapi.h>
#include <imm.h>
#include <ole2.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

// The window lives on a thread of its own, so that Windows' loops for moving, resizing and menus
// never hold up drawing. What happens to it goes into a queue the app's thread empties.

enum { QUEUE = 1024, ZONES = 512, NAMES = 64 * 1024 };
enum { MSG_DO = WM_APP + 1, MSG_TRAY, MSG_CURSOR };

typedef struct {
    IDropTarget drop;
    HWND hwnd;
    HANDLE thread, ready, wake, painted;
    SRWLOCK lock;
    RnEvent queue[QUEUE];
    uint32_t head, tail;
    RnZone zones[ZONES];
    uint32_t zone_count;
    HCURSOR cursor;
    RECT rest;
    POINT caret;
    LONG caret_h, min_w, min_h;
    uint32_t dpi;
    bool inside, sizing, tray, shown;
    UINT taskbar_made;
    DWORD click_at; POINT click; uint32_t clicks, button;
    WCHAR title[128], tip[128], menu[256], names[NAMES];
    uint32_t names_len;
    RECT start; bool start_max;
} RnWin;

#define WIN(id) ((RnWin *)(uintptr_t)(id))

uint32_t rn_wine(void) { return GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != NULL; }

static uint32_t mods(void) {
    return (GetKeyState(VK_SHIFT) < 0 ? 1 : 0) | (GetKeyState(VK_CONTROL) < 0 ? 2 : 0) | (GetKeyState(VK_MENU) < 0 ? 4 : 0);
}

static void tell(RnWin *w, RnEvent e) {
    e.mods = mods();
    AcquireSRWLockExclusive(&w->lock);
    RnEvent *last = w->head != w->tail ? &w->queue[(w->tail + QUEUE - 1) % QUEUE] : NULL;
    if (last && last->kind == e.kind && (e.kind == RN_MOVE || e.kind == RN_SIZE || e.kind == RN_DRAG)) *last = e;
    else if (last && last->kind == e.kind && e.kind == RN_WHEEL && last->mods == e.mods) { last->a += e.a; last->b += e.b; }
    else if ((w->tail + 1) % QUEUE != w->head) { w->queue[w->tail] = e; w->tail = (w->tail + 1) % QUEUE; }
    ReleaseSRWLockExclusive(&w->lock);
    SetEvent(w->wake);
}

static uint32_t zone_at(RnWin *w, int x, int y) {
    uint32_t kind = 0;
    AcquireSRWLockShared(&w->lock);
    for (uint32_t i = w->zone_count; i-- > 0;) {
        RnZone *z = &w->zones[i];
        if (x >= z->at[0] && y >= z->at[1] && x < z->at[2] && y < z->at[3]) { kind = z->kind; break; }
    }
    ReleaseSRWLockShared(&w->lock);
    return kind;
}

static void tray_set(RnWin *w, bool on) {
    NOTIFYICONDATAW d = { .cbSize = sizeof d, .hWnd = w->hwnd, .uID = 1, .uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP, .uCallbackMessage = MSG_TRAY };
    if (!on) { Shell_NotifyIconW(NIM_DELETE, &d); return; }
    UINT dpi = GetDpiForSystem();
    d.hIcon = LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetricsForDpi(SM_CXSMICON, dpi), GetSystemMetricsForDpi(SM_CYSMICON, dpi), 0);
    lstrcpynW(d.szTip, w->tip, ARRAYSIZE(d.szTip));
    Shell_NotifyIconW(NIM_DELETE, &d);
    Shell_NotifyIconW(NIM_ADD, &d);
    d.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &d);
    if (d.hIcon) DestroyIcon(d.hIcon);
}

static void tray_menu(RnWin *w, POINT at) {
    HMENU menu = CreatePopupMenu();
    UINT id = 0;
    for (WCHAR *p = w->menu; *p; ) {
        WCHAR item[128]; int n = 0;
        while (*p && *p != L'\n') { if (n < 127) item[n++] = *p; p++; }
        item[n] = 0;
        if (*p) p++;
        id++;
        if (n) AppendMenuW(menu, MF_STRING, id, item); else AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        if (id == 1) SetMenuDefaultItem(menu, 1, FALSE);
    }
    // Without the foreground the menu would stay open when the player clicks elsewhere.
    SetForegroundWindow(w->hwnd);
    UINT got = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, at.x, at.y, 0, w->hwnd, NULL);
    PostMessageW(w->hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (got) tell(w, (RnEvent){ .kind = RN_TRAY, .a = (int32_t)got });
}

static uint32_t clicks(RnWin *w, uint32_t button, POINT p) {
    DWORD now = GetMessageTime();
    bool again = w->clicks && w->button == button && now - w->click_at <= GetDoubleClickTime()
        && abs(p.x - w->click.x) <= GetSystemMetricsForDpi(SM_CXDOUBLECLK, w->dpi) && abs(p.y - w->click.y) <= GetSystemMetricsForDpi(SM_CYDOUBLECLK, w->dpi);
    w->clicks = again ? w->clicks + 1 : 1;
    w->click_at = now; w->click = p; w->button = button;
    return w->clicks;
}

// What the key types on this keyboard with only Shift and Caps Lock taken into account.
static uint32_t typed(WPARAM vk, LPARAM lp) {
    BYTE held[256] = { 0 };
    WCHAR out[8];
    if (GetKeyState(VK_SHIFT) < 0) held[VK_SHIFT] = 0x80;
    if (GetKeyState(VK_CAPITAL) & 1) held[VK_CAPITAL] = 1;
    int n = ToUnicodeEx((UINT)vk, (lp >> 16) & 0xff, held, out, 8, 1 << 2, GetKeyboardLayout(0));
    return n == 1 && out[0] >= 32 && out[0] != 127 ? out[0] : 0;
}

static void placed(RnWin *w) {
    if (IsZoomed(w->hwnd) || IsIconic(w->hwnd) || !w->shown) return;
    AcquireSRWLockExclusive(&w->lock);
    GetWindowRect(w->hwnd, &w->rest);
    ReleaseSRWLockExclusive(&w->lock);
}

static void cloak(HWND h, BOOL on) { DwmSetWindowAttribute(h, DWMWA_CLOAK, &on, sizeof on); }

static void act(RnWin *w, WPARAM what, LPARAM arg) {
    HWND h = w->hwnd;
    switch (what) {
    case RN_DO_MINIMIZE: ShowWindow(h, SW_MINIMIZE); break;
    case RN_DO_MAXIMIZE: ShowWindow(h, IsZoomed(h) ? SW_RESTORE : SW_MAXIMIZE); break;
    case RN_DO_UNVEIL: cloak(h, FALSE); break;
    case RN_DO_HIDE: ShowWindow(h, SW_HIDE); break;
    case RN_DO_OPEN:
        if (!IsWindowVisible(h)) cloak(h, TRUE);
        ShowWindow(h, IsIconic(h) ? SW_RESTORE : w->shown ? SW_SHOW : w->start_max ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
        w->shown = true;
        placed(w);
        SetForegroundWindow(h);
        break;
    case RN_DO_TRAY: w->tray = arg; tray_set(w, w->tray); break;
    case RN_DO_QUIT: DestroyWindow(h); break;
    }
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    RnWin *w = (RnWin *)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (!w) return DefWindowProcW(h, m, wp, lp);
    if (m == w->taskbar_made && w->tray) { tray_set(w, true); return 0; }
    switch (m) {
    case MSG_DO: act(w, wp, lp); return 0;
    case MSG_CURSOR: {
        POINT p; RECT r;
        GetCursorPos(&p); GetClientRect(h, &r); ScreenToClient(h, &p);
        if (PtInRect(&r, p) && w->inside) SetCursor(w->cursor);
        return 0;
    }
    case MSG_TRAY:
        if (LOWORD(lp) == NIN_SELECT || LOWORD(lp) == NIN_KEYSELECT) tell(w, (RnEvent){ .kind = RN_TRAY });
        if (LOWORD(lp) == WM_CONTEXTMENU) tray_menu(w, (POINT){ GET_X_LPARAM(wp), GET_Y_LPARAM(wp) });
        return 0;
    case WM_GETOBJECT: {
        LRESULT out;
        if (rn_access_answer((uint64_t)(uintptr_t)w, h, wp, lp, &out)) return out;
        break;
    }
    case WM_NCCALCSIZE:
        if (!wp) break;
        // Wine takes any difference with the window for a frame, and has the desktop add its own.
        if (IsZoomed(h) && !rn_wine()) {
            NCCALCSIZE_PARAMS *c = (NCCALCSIZE_PARAMS *)lp;
            MONITORINFO mi = { sizeof mi };
            GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
            c->rgrc[0] = mi.rcWork;
            // A maximized window over all of a screen would keep a taskbar that hides from coming up.
            if (EqualRect(&mi.rcWork, &mi.rcMonitor)) c->rgrc[0].bottom -= 1;
        }
        return 0;
    case WM_NCACTIVATE: return DefWindowProcW(h, m, wp, -1);
    case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST: {
        static const int hits[] = { HTCLIENT, HTCAPTION, HTTOP, HTBOTTOM, HTLEFT, HTRIGHT, HTTOPLEFT, HTTOPRIGHT, HTBOTTOMLEFT, HTBOTTOMRIGHT };
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(h, &p);
        uint32_t kind = zone_at(w, p.x, p.y);
        return kind < ARRAYSIZE(hits) ? hits[kind] : HTCLIENT;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *i = (MINMAXINFO *)lp;
        i->ptMinTrackSize = (POINT){ MulDiv(w->min_w, w->dpi, 96), MulDiv(w->min_h, w->dpi, 96) };
        if (rn_wine()) {
            MONITORINFO mi = { sizeof mi };
            GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
            i->ptMaxPosition = (POINT){ mi.rcWork.left, mi.rcWork.top };
            i->ptMaxSize = (POINT){ mi.rcWork.right - mi.rcWork.left, mi.rcWork.bottom - mi.rcWork.top };
        }
        return 0;
    }
    case WM_ENTERSIZEMOVE: w->sizing = true; return 0;
    case WM_EXITSIZEMOVE: w->sizing = false; placed(w); return 0;
    case WM_MOVE: placed(w); return 0;
    case WM_SIZE:
        if (wp == SIZE_MINIMIZED) { tell(w, (RnEvent){ .kind = RN_SHOWN, .a = 0 }); return 0; }
        ResetEvent(w->painted);
        tell(w, (RnEvent){ .kind = RN_SIZE, .a = LOWORD(lp), .b = HIWORD(lp), .c = wp == SIZE_MAXIMIZED });
        placed(w);
        // Holds the frame until what is in it has been drawn at its size.
        if (w->sizing) WaitForSingleObject(w->painted, 60);
        return 0;
    case WM_SHOWWINDOW: tell(w, (RnEvent){ .kind = RN_SHOWN, .a = wp ? 1 : 0 }); break;
    case WM_DPICHANGED: {
        RECT *r = (RECT *)lp;
        w->dpi = HIWORD(wp);
        tell(w, (RnEvent){ .kind = RN_SCALE, .a = (int32_t)w->dpi });
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SETFOCUS: tell(w, (RnEvent){ .kind = RN_FOCUS, .a = 1 }); return 0;
    case WM_KILLFOCUS: tell(w, (RnEvent){ .kind = RN_FOCUS, .a = 0 }); return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) != HTCLIENT) break;
        SetCursor(w->cursor);
        return TRUE;
    case WM_MOUSEMOVE:
        if (!w->inside) {
            TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 };
            w->inside = TrackMouseEvent(&t);
        }
        tell(w, (RnEvent){ .kind = RN_MOVE, .a = GET_X_LPARAM(lp), .b = GET_Y_LPARAM(lp) });
        return 0;
    case WM_MOUSELEAVE: w->inside = false; tell(w, (RnEvent){ .kind = RN_LEAVE }); return 0;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: {
        uint32_t b = m == WM_LBUTTONDOWN ? 0 : m == WM_RBUTTONDOWN ? 1 : 2;
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        SetCapture(h);
        tell(w, (RnEvent){ .kind = RN_DOWN, .a = p.x, .b = p.y, .c = (int32_t)b, .more = clicks(w, b, p) });
        return 0;
    }
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP:
        tell(w, (RnEvent){ .kind = RN_UP, .a = GET_X_LPARAM(lp), .b = GET_Y_LPARAM(lp), .c = m == WM_LBUTTONUP ? 0 : m == WM_RBUTTONUP ? 1 : 2 });
        // Comes after, since it says that the press was lost.
        if (!(wp & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON))) ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED: if ((HWND)lp != h) tell(w, (RnEvent){ .kind = RN_LOST }); return 0;
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
        UINT lines = 3;
        SystemParametersInfoW(m == WM_MOUSEWHEEL ? SPI_GETWHEELSCROLLLINES : SPI_GETWHEELSCROLLCHARS, 0, &lines, 0);
        int d = GET_WHEEL_DELTA_WPARAM(wp);
        tell(w, (RnEvent){ .kind = RN_WHEEL, .a = m == WM_MOUSEWHEEL ? -d : 0, .b = m == WM_MOUSEHWHEEL ? d : 0, .c = (int32_t)lines });
        return 0;
    }
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        // Alt+F4 and Alt+Space are Windows' own.
        if (m == WM_SYSKEYDOWN && (wp == VK_F4 || wp == VK_SPACE)) break;
        if (wp == VK_PROCESSKEY) break;
        tell(w, (RnEvent){ .kind = RN_KEY, .a = (int32_t)wp, .b = (lp >> 30) & 1, .c = (int32_t)typed(wp, lp) });
        return 0;
    case WM_CHAR:
        if (wp >= 32 && wp != 127) tell(w, (RnEvent){ .kind = RN_CHAR, .a = (int32_t)wp });
        return 0;
    case WM_SYSCHAR: if (wp != VK_SPACE) return 0; break;
    case WM_SYSCOMMAND: if ((wp & 0xfff0) == SC_KEYMENU && lp != VK_SPACE) return 0; break;
    case WM_IME_STARTCOMPOSITION: {
        HIMC c = ImmGetContext(h);
        if (c) {
            COMPOSITIONFORM f = { CFS_POINT, w->caret };
            LOGFONTW font = { .lfHeight = -MulDiv(w->caret_h, 4, 5), .lfFaceName = L"Segoe UI" };
            ImmSetCompositionWindow(c, &f);
            ImmSetCompositionFontW(c, &font);
            ImmReleaseContext(h, c);
        }
        break;
    }
    case WM_CLOSE: tell(w, (RnEvent){ .kind = RN_CLOSE }); return 0;
    case WM_ENDSESSION:
        if (wp) { ResetEvent(w->painted); tell(w, (RnEvent){ .kind = RN_END }); WaitForSingleObject(w->painted, 2000); }
        return 0;
    case WM_DESTROY:
        if (w->tray) tray_set(w, false);
        RevokeDragDrop(h);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static RnWin *over(IDropTarget *t) { return (RnWin *)t; }

static HRESULT STDMETHODCALLTYPE drop_query(IDropTarget *t, REFIID id, void **out) {
    if (IsEqualIID(id, &IID_IUnknown) || IsEqualIID(id, &IID_IDropTarget)) { *out = t; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE drop_ref(IDropTarget *t) { (void)t; return 1; }

static HRESULT STDMETHODCALLTYPE drop_over(IDropTarget *t, DWORD keys, POINTL at, DWORD *effect) {
    (void)keys;
    POINT p = { at.x, at.y };
    ScreenToClient(over(t)->hwnd, &p);
    *effect = over(t)->names_len ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    if (over(t)->names_len) tell(over(t), (RnEvent){ .kind = RN_DRAG, .a = p.x, .b = p.y, .c = 1 });
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE drop_enter(IDropTarget *t, IDataObject *data, DWORD keys, POINTL at, DWORD *effect) {
    RnWin *w = over(t);
    FORMATETC f = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM s = { 0 };
    AcquireSRWLockExclusive(&w->lock);
    w->names_len = 0;
    if (SUCCEEDED(data->lpVtbl->GetData(data, &f, &s))) {
        HDROP drop = (HDROP)s.hGlobal;
        UINT n = DragQueryFileW(drop, ~0u, NULL, 0);
        for (UINT i = 0; i < n; i++) {
            UINT len = DragQueryFileW(drop, i, NULL, 0);
            if (w->names_len + len + 2 > NAMES) break;
            DragQueryFileW(drop, i, w->names + w->names_len, len + 1);
            w->names_len += len + 1;
            w->names[w->names_len - 1] = L'\n';
        }
        ReleaseStgMedium(&s);
    }
    ReleaseSRWLockExclusive(&w->lock);
    return drop_over(t, keys, at, effect);
}
static HRESULT STDMETHODCALLTYPE drop_leave(IDropTarget *t) { tell(over(t), (RnEvent){ .kind = RN_DRAG, .c = 0 }); return S_OK; }
static HRESULT STDMETHODCALLTYPE drop_drop(IDropTarget *t, IDataObject *data, DWORD keys, POINTL at, DWORD *effect) {
    (void)data;
    drop_over(t, keys, at, effect);
    POINT p = { at.x, at.y };
    ScreenToClient(over(t)->hwnd, &p);
    if (over(t)->names_len) tell(over(t), (RnEvent){ .kind = RN_DROP, .a = p.x, .b = p.y });
    return S_OK;
}
static IDropTargetVtbl drops = { drop_query, drop_ref, drop_ref, drop_enter, drop_over, drop_leave, drop_drop };

static LONG between(LONG v, LONG lo, LONG hi) { return v < lo ? lo : v > hi ? hi : v; }

// Keeps the window on a screen that is there, no smaller than its least size.
static void settle(RnWin *w, uint32_t flags, LONG wide, LONG high) {
    RECT *r = &w->start;
    HMONITOR on = flags & RN_CENTER ? MonitorFromPoint((POINT){ 0 }, MONITOR_DEFAULTTOPRIMARY) : MonitorFromRect(r, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof mi };
    UINT dpi = 96, same = 96;
    GetMonitorInfoW(on, &mi);
    GetDpiForMonitor(on, MDT_EFFECTIVE_DPI, &dpi, &same);
    RECT a = mi.rcWork;
    LONG room_w = a.right - a.left, room_h = a.bottom - a.top;
    w->dpi = dpi;
    if (flags & RN_CENTER) { wide = MulDiv(wide, dpi, 96); high = MulDiv(high, dpi, 96); }
    wide = min(max(wide, MulDiv(w->min_w, dpi, 96)), room_w);
    high = min(max(high, MulDiv(w->min_h, dpi, 96)), room_h);
    if (flags & RN_CENTER) { r->left = a.left + (room_w - wide) / 2; r->top = a.top + (room_h - high) / 2; }
    r->left = between(r->left, a.left, a.right - wide);
    r->top = between(r->top, a.top, a.bottom - high);
    r->right = r->left + wide;
    r->bottom = r->top + high;
}

static DWORD WINAPI live(void *arg) {
    RnWin *w = arg;
    OleInitialize(NULL);
    HINSTANCE me = GetModuleHandleW(NULL);
    WNDCLASSEXW c = { .cbSize = sizeof c, .style = CS_HREDRAW | CS_VREDRAW, .lpfnWndProc = proc, .hInstance = me, .lpszClassName = L"RuneWindow",
        .hIcon = LoadIconW(me, MAKEINTRESOURCEW(1)), .hCursor = LoadCursorW(NULL, IDC_ARROW) };
    RegisterClassExW(&c);
    w->taskbar_made = RegisterWindowMessageW(L"TaskbarCreated");
    RECT r = w->start;
    HWND h = CreateWindowExW(rn_wine() ? 0 : WS_EX_NOREDIRECTIONBITMAP, c.lpszClassName, w->title, WS_OVERLAPPEDWINDOW, r.left, r.top, r.right - r.left, r.bottom - r.top, NULL, NULL, me, NULL);
    w->hwnd = h;
    if (h) {
        w->dpi = GetDpiForWindow(h);
        w->rest = r;
        cloak(h, TRUE);
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)w);
        // Asks for the frame anew, now that `proc` can leave it out.
        SetWindowPos(h, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
        BOOL dark = TRUE;
        DwmSetWindowAttribute(h, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
        RegisterDragDrop(h, &w->drop);
    }
    SetEvent(w->ready);
    MSG m;
    while (h && GetMessageW(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    OleUninitialize();
    return 0;
}

uint64_t rn_win_make(const uint16_t *title, int32_t x, int32_t y, uint32_t wide, uint32_t high, uint32_t min_w, uint32_t min_h, uint32_t flags) {
    RnWin *w = calloc(1, sizeof *w);
    if (!w) return 0;
    w->drop.lpVtbl = &drops;
    w->min_w = (LONG)min_w; w->min_h = (LONG)min_h;
    w->start_max = flags & RN_MAXIMIZED;
    w->start = (RECT){ x, y, x + (LONG)wide, y + (LONG)high };
    lstrcpynW(w->title, title, ARRAYSIZE(w->title));
    w->cursor = LoadCursorW(NULL, IDC_ARROW);
    w->ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    w->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    w->painted = CreateEventW(NULL, TRUE, FALSE, NULL);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    settle(w, flags, (LONG)wide, (LONG)high);
    w->thread = CreateThread(NULL, 0, live, w, 0, NULL);
    if (w->thread) WaitForSingleObject(w->ready, INFINITE);
    if (!w->hwnd) { free(w); return 0; }
    return (uint64_t)(uintptr_t)w;
}

uint64_t rn_win_handle(uint64_t win) { return (uint64_t)(uintptr_t)WIN(win)->hwnd; }
uint32_t rn_win_dpi(uint64_t win) { return WIN(win)->dpi; }

void rn_win_drop(uint64_t win) {
    RnWin *w = WIN(win);
    PostMessageW(w->hwnd, MSG_DO, RN_DO_QUIT, 0);
    WaitForSingleObject(w->thread, 5000);
}

void rn_win_wait(uint64_t win, uint32_t ms) { WaitForSingleObject(WIN(win)->wake, ms); }
void rn_win_wake(uint64_t win) { SetEvent(WIN(win)->wake); }
void rn_win_painted(uint64_t win) { SetEvent(WIN(win)->painted); }

uint32_t rn_win_next(uint64_t win, RnEvent *out) {
    RnWin *w = WIN(win);
    AcquireSRWLockExclusive(&w->lock);
    uint32_t any = w->head != w->tail;
    if (any) { *out = w->queue[w->head]; w->head = (w->head + 1) % QUEUE; }
    ReleaseSRWLockExclusive(&w->lock);
    return any;
}

void rn_win_zones(uint64_t win, const RnZone *zones, uint64_t count) {
    RnWin *w = WIN(win);
    // The last ones are on top, and so the ones to keep.
    uint64_t skip = count > ZONES ? count - ZONES : 0;
    AcquireSRWLockExclusive(&w->lock);
    w->zone_count = (uint32_t)(count - skip);
    memcpy(w->zones, zones + skip, w->zone_count * sizeof *zones);
    ReleaseSRWLockExclusive(&w->lock);
}

void rn_win_do(uint64_t win, uint32_t what, uint32_t arg) { PostMessageW(WIN(win)->hwnd, MSG_DO, what, arg); }

void rn_win_cursor(uint64_t win, uint32_t kind) {
    static const LPCWSTR names[] = { IDC_ARROW, IDC_HAND, IDC_IBEAM, IDC_SIZEWE };
    HCURSOR now = LoadCursorW(NULL, names[kind < 4 ? kind : 0]);
    if (now == WIN(win)->cursor) return;
    WIN(win)->cursor = now;
    PostMessageW(WIN(win)->hwnd, MSG_CURSOR, 0, 0);
}

void rn_win_caret(uint64_t win, int32_t x, int32_t y, int32_t h) { WIN(win)->caret = (POINT){ x, y }; WIN(win)->caret_h = h; }

// `menu` has an item a line; an empty one parts them.
void rn_win_tray(uint64_t win, uint32_t on, const uint16_t *tip, const uint16_t *menu) {
    lstrcpynW(WIN(win)->tip, tip, 128);
    lstrcpynW(WIN(win)->menu, menu, 256);
    rn_win_do(win, RN_DO_TRAY, on);
}

void rn_win_place(uint64_t win, int32_t *out) {
    RnWin *w = WIN(win);
    AcquireSRWLockShared(&w->lock);
    RECT r = w->rest;
    ReleaseSRWLockShared(&w->lock);
    out[0] = r.left; out[1] = r.top; out[2] = r.right - r.left; out[3] = r.bottom - r.top; out[4] = IsZoomed(w->hwnd) != 0;
}

uint32_t rn_win_files(uint64_t win, uint16_t *out, uint64_t cap) {
    RnWin *w = WIN(win);
    AcquireSRWLockShared(&w->lock);
    uint32_t n = w->names_len <= cap ? w->names_len : 0;
    memcpy(out, w->names, n * sizeof *out);
    ReleaseSRWLockShared(&w->lock);
    return n;
}

static bool clip_open(HWND h) {
    for (int i = 0; i < 20; i++) { if (OpenClipboard(h)) return true; Sleep(5); }
    return false;
}

// Hands the app what a screen reader wants done with an element.
void rn_win_ask(uint64_t win, int32_t verb, uint64_t id) { tell(WIN(win), (RnEvent){ .kind = RN_ASK, .a = verb, .b = (int32_t)(uint32_t)id, .c = (int32_t)(uint32_t)(id >> 32) }); }

uint32_t rn_clip_set(uint64_t win, const uint16_t *text, uint64_t len) {
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (len + 1) * 2);
    if (!mem) return 0;
    uint16_t *p = GlobalLock(mem);
    memcpy(p, text, len * 2);
    p[len] = 0;
    GlobalUnlock(mem);
    uint32_t ok = 0;
    if (clip_open(WIN(win)->hwnd)) {
        EmptyClipboard();
        ok = SetClipboardData(CF_UNICODETEXT, mem) != NULL;
        CloseClipboard();
    }
    if (!ok) GlobalFree(mem);
    return ok;
}

// The clipboard's text; how long it is, or 0 without any. Call again with room if it didn't fit.
uint32_t rn_clip_get(uint64_t win, uint16_t *out, uint64_t cap) {
    uint32_t n = 0;
    if (!clip_open(WIN(win)->hwnd)) return 0;
    HANDLE mem = GetClipboardData(CF_UNICODETEXT);
    const uint16_t *p = mem ? GlobalLock(mem) : NULL;
    if (p) {
        size_t most = GlobalSize(mem) / 2;
        while (n < most && p[n]) n++;
        if (n <= cap) memcpy(out, p, n * 2);
        GlobalUnlock(mem);
    }
    CloseClipboard();
    return n;
}
