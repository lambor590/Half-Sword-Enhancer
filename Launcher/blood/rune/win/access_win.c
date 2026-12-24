#include "rune_win.h"
#include <windows.h>
#include <ole2.h>
#include <uiautomation.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "access_win.h"

// What a screen reader is told. Its calls come on threads of their own, so they read a copy of
// the last frame's tree under a lock. There is one tree, for the one window with a view.

static SRWLOCK lock = SRWLOCK_INIT;
static struct { HWND hwnd; uint64_t win, focus; RnAccess *all; uint64_t count; WCHAR *text; uint64_t len; WCHAR *typed; } tree;
static HANDLE filled;
static volatile LONG asked;

static struct {
    LRESULT (WINAPI *give)(HWND, WPARAM, LPARAM, IRawElementProviderSimple *);
    HRESULT (WINAPI *host)(HWND, IRawElementProviderSimple **);
    BOOL (WINAPI *listening)(void);
    HRESULT (WINAPI *event)(IRawElementProviderSimple *, EVENTID);
    HRESULT (WINAPI *changed)(IRawElementProviderSimple *, enum StructureChangeType, int *, int);
    HRESULT (WINAPI *property)(IRawElementProviderSimple *, PROPERTYID, VARIANT, VARIANT);
} uia;

enum { FOCUSABLE = 1, DISABLED = 2, CHECKABLE = 4, CHECKED = 8, HIDDEN = 16, PRESSABLE = 32 };
enum { BUTTON = 1, TAB, TABS, RADIO, RADIOS, SWITCH, STATUS, HEADING, LIST, ITEM, OPTIONS, OPTION, DIALOG, SLIDER, FIELD, LINK, TEXT };
enum { DO_NOTHING, DO_PRESS, DO_FOCUS, DO_REVEAL, DO_TYPE };

typedef struct {
    IRawElementProviderSimple simple;
    IRawElementProviderFragment part;
    IRawElementProviderFragmentRoot root;
    IInvokeProvider press;
    IToggleProvider toggle;
    ISelectionItemProvider pick;
    IValueProvider value_;
    IScrollItemProvider reveal;
    LONG refs;
    uint64_t id;
} Peer;

static Peer *peer(uint64_t id);

// The node called `id`, with the lock held; -1 if it is gone.
static int64_t find(uint64_t id) {
    for (uint64_t i = 0; i < tree.count; i++) if (tree.all[i].id == id) return (int64_t)i;
    return -1;
}

static bool look(uint64_t id, RnAccess *out) {
    AcquireSRWLockShared(&lock);
    int64_t i = find(id);
    if (i >= 0) *out = tree.all[i];
    ReleaseSRWLockShared(&lock);
    return i >= 0;
}

static BSTR words(uint32_t at, uint32_t len) {
    AcquireSRWLockShared(&lock);
    BSTR s = (uint64_t)at + len <= tree.len ? SysAllocStringLen(tree.text + at, len) : NULL;
    ReleaseSRWLockShared(&lock);
    return s;
}

static HRESULT ask(uint64_t id, int verb) {
    RnAccess n;
    if (!look(id, &n)) return UIA_E_ELEMENTNOTAVAILABLE;
    if (n.flags & DISABLED && verb != DO_REVEAL) return UIA_E_ELEMENTNOTENABLED;
    rn_win_ask(tree.win, verb, id);
    return S_OK;
}

static HRESULT get(Peer *p, REFIID id, void **out) {
    RnAccess n = { 0 };
    look(p->id, &n);
    void *got = NULL;
    if (IsEqualIID(id, &IID_IUnknown) || IsEqualIID(id, &IID_IRawElementProviderSimple)) got = &p->simple;
    else if (IsEqualIID(id, &IID_IRawElementProviderFragment)) got = &p->part;
    else if (IsEqualIID(id, &IID_IRawElementProviderFragmentRoot) && p->id == 0) got = &p->root;
    else if (IsEqualIID(id, &IID_IInvokeProvider)) got = &p->press;
    else if (IsEqualIID(id, &IID_IToggleProvider)) got = &p->toggle;
    else if (IsEqualIID(id, &IID_ISelectionItemProvider)) got = &p->pick;
    else if (IsEqualIID(id, &IID_IValueProvider)) got = &p->value_;
    else if (IsEqualIID(id, &IID_IScrollItemProvider)) got = &p->reveal;
    *out = got;
    if (!got) return E_NOINTERFACE;
    InterlockedIncrement(&p->refs);
    return S_OK;
}

static ULONG drop(Peer *p) {
    LONG left = InterlockedDecrement(&p->refs);
    if (!left) free(p);
    return (ULONG)left;
}

#define OF(face, me) CONTAINING_RECORD(me, Peer, face)
#define COMMON(T, face) \
    static HRESULT STDMETHODCALLTYPE face##_get(T *me, REFIID id, void **out) { return get(OF(face, me), id, out); } \
    static ULONG STDMETHODCALLTYPE face##_keep(T *me) { return (ULONG)InterlockedIncrement(&OF(face, me)->refs); } \
    static ULONG STDMETHODCALLTYPE face##_drop(T *me) { return drop(OF(face, me)); }

COMMON(IRawElementProviderSimple, simple)
COMMON(IRawElementProviderFragment, part)
COMMON(IRawElementProviderFragmentRoot, root)
COMMON(IInvokeProvider, press)
COMMON(IToggleProvider, toggle)
COMMON(ISelectionItemProvider, pick)
COMMON(IValueProvider, value_)
COMMON(IScrollItemProvider, reveal)

static HRESULT STDMETHODCALLTYPE simple_options(IRawElementProviderSimple *me, enum ProviderOptions *out) { (void)me; *out = ProviderOptions_ServerSideProvider; return S_OK; }

static bool picks(RnAccess n) { return n.role == RADIO || n.role == TAB || n.role == OPTION || (n.role == ITEM && n.flags & CHECKABLE); }

static HRESULT STDMETHODCALLTYPE simple_pattern(IRawElementProviderSimple *me, PATTERNID id, IUnknown **out) {
    Peer *p = OF(simple, me);
    RnAccess n;
    *out = NULL;
    if (p->id == 0 || !look(p->id, &n)) return S_OK;
    void *got = NULL;
    if (id == UIA_TogglePatternId && n.role == SWITCH) got = &p->toggle;
    if (id == UIA_SelectionItemPatternId && picks(n)) got = &p->pick;
    if (id == UIA_InvokePatternId && n.flags & PRESSABLE && n.role != SWITCH && n.role != FIELD && !(picks(n) && n.role != ITEM)) got = &p->press;
    if (id == UIA_ValuePatternId && n.role == FIELD) got = &p->value_;
    if (id == UIA_ScrollItemPatternId) got = &p->reveal;
    if (got) { InterlockedIncrement(&p->refs); *out = got; }
    return S_OK;
}

static long kind(uint32_t role) {
    switch (role) {
    case BUTTON: case SWITCH: return UIA_ButtonControlTypeId;
    case TAB: return UIA_TabItemControlTypeId;
    case TABS: return UIA_TabControlTypeId;
    case RADIO: return UIA_RadioButtonControlTypeId;
    case LIST: case OPTIONS: return UIA_ListControlTypeId;
    case ITEM: case OPTION: return UIA_ListItemControlTypeId;
    case DIALOG: return UIA_WindowControlTypeId;
    case SLIDER: return UIA_SliderControlTypeId;
    case FIELD: return UIA_EditControlTypeId;
    case LINK: return UIA_HyperlinkControlTypeId;
    case TEXT: case HEADING: case STATUS: return UIA_TextControlTypeId;
    }
    return UIA_GroupControlTypeId;
}

static void yes(VARIANT *v, bool on) { v->vt = VT_BOOL; v->boolVal = on ? VARIANT_TRUE : VARIANT_FALSE; }
static void number(VARIANT *v, long n) { v->vt = VT_I4; v->lVal = n; }
static void string(VARIANT *v, uint32_t at, uint32_t len) { if (len) { v->vt = VT_BSTR; v->bstrVal = words(at, len); } }

static HRESULT STDMETHODCALLTYPE simple_property(IRawElementProviderSimple *me, PROPERTYID id, VARIANT *v) {
    Peer *p = OF(simple, me);
    RnAccess n;
    VariantInit(v);
    if (p->id == 0) return S_OK;
    if (!look(p->id, &n)) return UIA_E_ELEMENTNOTAVAILABLE;
    switch (id) {
    case UIA_NamePropertyId: string(v, n.name, n.name_len); break;
    case UIA_HelpTextPropertyId: string(v, n.help, n.help_len); break;
    case UIA_ControlTypePropertyId: number(v, kind(n.role)); break;
    case UIA_IsEnabledPropertyId: yes(v, !(n.flags & DISABLED)); break;
    case UIA_IsKeyboardFocusablePropertyId: yes(v, n.flags & FOCUSABLE); break;
    case UIA_HasKeyboardFocusPropertyId: yes(v, tree.focus == p->id && GetForegroundWindow() == tree.hwnd); break;
    case UIA_IsOffscreenPropertyId: yes(v, n.flags & HIDDEN); break;
    case UIA_IsDialogPropertyId: yes(v, n.role == DIALOG); break;
    case UIA_HeadingLevelPropertyId: if (n.role == HEADING) number(v, HeadingLevel2); break;
    case UIA_LiveSettingPropertyId: if (n.role == STATUS) number(v, Polite); break;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE simple_host(IRawElementProviderSimple *me, IRawElementProviderSimple **out) {
    *out = NULL;
    return OF(simple, me)->id == 0 ? uia.host(tree.hwnd, out) : S_OK;
}

static HRESULT STDMETHODCALLTYPE part_go(IRawElementProviderFragment *me, enum NavigateDirection way, IRawElementProviderFragment **out) {
    Peer *p = OF(part, me);
    *out = NULL;
    AcquireSRWLockShared(&lock);
    int64_t at = p->id == 0 ? -1 : find(p->id), to = -2;
    bool gone = p->id != 0 && at < 0;
    if (!gone) {
        // The window itself is over the first node, which has no parent.
        int64_t up = at < 0 ? -2 : tree.all[at].parent;
        int64_t end = (int64_t)tree.count;
        if (way == NavigateDirection_Parent) to = up;
        if (way == NavigateDirection_FirstChild) { for (int64_t i = at + 1; i < end; i++) if (tree.all[i].parent == at) { to = i; break; } }
        if (way == NavigateDirection_LastChild) { for (int64_t i = end; i-- > at + 1;) if (tree.all[i].parent == at) { to = i; break; } }
        if (way == NavigateDirection_NextSibling && at >= 0) { for (int64_t i = at + 1; i < end; i++) if (tree.all[i].parent == up) { to = i; break; } }
        if (way == NavigateDirection_PreviousSibling) { for (int64_t i = at; i-- > 0;) if (tree.all[i].parent == up) { to = i; break; } }
    }
    uint64_t id = to >= 0 ? tree.all[to].id : 0;
    ReleaseSRWLockShared(&lock);
    if (gone) return UIA_E_ELEMENTNOTAVAILABLE;
    if (to >= -1) { Peer *q = peer(id); if (!q) return E_OUTOFMEMORY; *out = &q->part; }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE part_id(IRawElementProviderFragment *me, SAFEARRAY **out) {
    Peer *p = OF(part, me);
    *out = NULL;
    if (p->id == 0) return S_OK;
    int ids[3] = { UiaAppendRuntimeId, (int)(uint32_t)p->id, (int)(uint32_t)(p->id >> 32) };
    *out = SafeArrayCreateVector(VT_I4, 0, 3);
    for (LONG i = 0; *out && i < 3; i++) SafeArrayPutElement(*out, &i, &ids[i]);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE part_box(IRawElementProviderFragment *me, struct UiaRect *out) {
    Peer *p = OF(part, me);
    RnAccess n;
    *out = (struct UiaRect){ 0 };
    if (p->id == 0) return S_OK;
    if (!look(p->id, &n)) return UIA_E_ELEMENTNOTAVAILABLE;
    POINT o = { 0, 0 };
    ClientToScreen(tree.hwnd, &o);
    *out = (struct UiaRect){ o.x + n.at[0], o.y + n.at[1], n.at[2] - n.at[0], n.at[3] - n.at[1] };
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE part_roots(IRawElementProviderFragment *me, SAFEARRAY **out) { (void)me; *out = NULL; return S_OK; }
static HRESULT STDMETHODCALLTYPE part_focus(IRawElementProviderFragment *me) { uint64_t id = OF(part, me)->id; return id ? ask(id, DO_FOCUS) : S_OK; }
static HRESULT STDMETHODCALLTYPE part_root(IRawElementProviderFragment *me, IRawElementProviderFragmentRoot **out) {
    (void)me;
    Peer *p = peer(0);
    *out = p ? &p->root : NULL;
    return p ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE root_at(IRawElementProviderFragmentRoot *me, double x, double y, IRawElementProviderFragment **out) {
    (void)me;
    POINT o = { 0, 0 };
    ClientToScreen(tree.hwnd, &o);
    x -= o.x; y -= o.y;
    uint64_t id = 0;
    AcquireSRWLockShared(&lock);
    for (uint64_t i = tree.count; i-- > 0;) {
        RnAccess *n = &tree.all[i];
        if (!(n->flags & HIDDEN) && x >= n->at[0] && y >= n->at[1] && x < n->at[2] && y < n->at[3]) { id = n->id; break; }
    }
    ReleaseSRWLockShared(&lock);
    Peer *p = peer(id);
    *out = p ? &p->part : NULL;
    return p ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE root_focus(IRawElementProviderFragmentRoot *me, IRawElementProviderFragment **out) {
    (void)me;
    RnAccess n;
    uint64_t id = tree.focus;
    *out = NULL;
    if (!id || !look(id, &n)) return S_OK;
    Peer *p = peer(id);
    *out = p ? &p->part : NULL;
    return p ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE press_do(IInvokeProvider *me) { return ask(OF(press, me)->id, DO_PRESS); }
static HRESULT STDMETHODCALLTYPE toggle_do(IToggleProvider *me) { return ask(OF(toggle, me)->id, DO_PRESS); }
static HRESULT STDMETHODCALLTYPE toggle_is(IToggleProvider *me, enum ToggleState *out) {
    RnAccess n;
    if (!look(OF(toggle, me)->id, &n)) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = n.flags & CHECKED ? ToggleState_On : ToggleState_Off;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE pick_do(ISelectionItemProvider *me) { return ask(OF(pick, me)->id, DO_PRESS); }
static HRESULT STDMETHODCALLTYPE pick_no(ISelectionItemProvider *me) { (void)me; return UIA_E_INVALIDOPERATION; }
static HRESULT STDMETHODCALLTYPE pick_is(ISelectionItemProvider *me, BOOL *out) {
    RnAccess n;
    if (!look(OF(pick, me)->id, &n)) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = (n.flags & CHECKED) != 0;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE pick_of(ISelectionItemProvider *me, IRawElementProviderSimple **out) { (void)me; *out = NULL; return S_OK; }

static HRESULT STDMETHODCALLTYPE value_set(IValueProvider *me, LPCWSTR text) {
    WCHAR *copy = _wcsdup(text ? text : L"");
    AcquireSRWLockExclusive(&lock);
    free(tree.typed);
    tree.typed = copy;
    ReleaseSRWLockExclusive(&lock);
    return ask(OF(value_, me)->id, DO_TYPE);
}
static HRESULT STDMETHODCALLTYPE value_get(IValueProvider *me, BSTR *out) {
    RnAccess n;
    if (!look(OF(value_, me)->id, &n)) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = words(n.value, n.value_len);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE value_fixed(IValueProvider *me, BOOL *out) { (void)me; *out = FALSE; return S_OK; }
static HRESULT STDMETHODCALLTYPE reveal_do(IScrollItemProvider *me) { return ask(OF(reveal, me)->id, DO_REVEAL); }

static IRawElementProviderSimpleVtbl simples = { simple_get, simple_keep, simple_drop, simple_options, simple_pattern, simple_property, simple_host };
static IRawElementProviderFragmentVtbl parts = { part_get, part_keep, part_drop, part_go, part_id, part_box, part_roots, part_focus, part_root };
static IRawElementProviderFragmentRootVtbl roots = { root_get, root_keep, root_drop, root_at, root_focus };
static IInvokeProviderVtbl presses = { press_get, press_keep, press_drop, press_do };
static IToggleProviderVtbl toggles = { toggle_get, toggle_keep, toggle_drop, toggle_do, toggle_is };
static ISelectionItemProviderVtbl picking = { pick_get, pick_keep, pick_drop, pick_do, pick_do, pick_no, pick_is, pick_of };
static IValueProviderVtbl values = { value__get, value__keep, value__drop, value_set, value_get, value_fixed };
static IScrollItemProviderVtbl reveals = { reveal_get, reveal_keep, reveal_drop, reveal_do };

static Peer *peer(uint64_t id) {
    Peer *p = calloc(1, sizeof *p);
    if (p) *p = (Peer){ { &simples }, { &parts }, { &roots }, { &presses }, { &toggles }, { &picking }, { &values }, { &reveals }, 1, id };
    return p;
}

bool rn_access_answer(uint64_t win, HWND h, WPARAM wp, LPARAM lp, LRESULT *out) {
    if ((long)lp != UiaRootObjectId) return false;
    if (!uia.give) {
        HMODULE m = LoadLibraryExW(L"uiautomationcore.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return false;
        uia.host = (void *)GetProcAddress(m, "UiaHostProviderFromHwnd");
        uia.listening = (void *)GetProcAddress(m, "UiaClientsAreListening");
        uia.event = (void *)GetProcAddress(m, "UiaRaiseAutomationEvent");
        uia.changed = (void *)GetProcAddress(m, "UiaRaiseStructureChangedEvent");
        uia.property = (void *)GetProcAddress(m, "UiaRaiseAutomationPropertyChangedEvent");
        uia.give = (void *)GetProcAddress(m, "UiaReturnRawElementProvider");
        filled = CreateEventW(NULL, TRUE, FALSE, NULL);
        tree.hwnd = h;
        tree.win = win;
        InterlockedExchange(&asked, 1);
        rn_win_ask(win, DO_NOTHING, 0);
        WaitForSingleObject(filled, 300);
    }
    Peer *p = peer(0);
    if (!p) return false;
    *out = uia.give(h, wp, lp, &p->simple);
    drop(p);
    return true;
}

uint32_t rn_access_on(void) { return asked && uia.listening && (!tree.count || uia.listening()); }

static void say(uint64_t id, EVENTID what) {
    Peer *p = peer(id);
    if (!p) return;
    uia.event(&p->simple, what);
    drop(p);
}

void rn_access(const RnAccess *all, uint64_t count, const uint16_t *text, uint64_t len, uint64_t focus) {
    if (tree.count == count && tree.len == len && tree.focus == focus && !memcmp(tree.all, all, count * sizeof *all) && !memcmp(tree.text, text, len * 2)) return;
    RnAccess *mine = malloc(count * sizeof *all + 1);
    WCHAR *said = malloc(len * 2 + 2);
    if (!mine || !said) { free(mine); free(said); return; }
    memcpy(mine, all, count * sizeof *all);
    memcpy(said, text, len * 2);
    AcquireSRWLockExclusive(&lock);
    RnAccess *old = tree.all;
    WCHAR *before = tree.text;
    uint64_t had = tree.count;
    bool moved = tree.focus != focus, other = had != count;
    tree.all = mine; tree.count = count; tree.text = said; tree.len = len; tree.focus = focus;
    ReleaseSRWLockExclusive(&lock);
    SetEvent(filled);

    for (uint64_t i = 0; i < count && !other; i++) other = old[i].id != all[i].id;
    if (other) {
        Peer *p = peer(0);
        if (p) { uia.changed(&p->simple, StructureChangeType_ChildrenInvalidated, NULL, 0); drop(p); }
    }
    for (uint64_t i = 0; i < count; i++) {
        const RnAccess *n = &all[i], *was = NULL;
        for (uint64_t j = 0; j < had && !was; j++) if (old[j].id == n->id) was = &old[j];
        if (n->role == STATUS && (!was || was->name_len != n->name_len || memcmp(before + was->name, text + n->name, n->name_len * 2))) say(n->id, UIA_LiveRegionChangedEventId);
        if (!was || (was->flags & CHECKED) == (n->flags & CHECKED)) continue;
        if (picks(*n) && n->flags & CHECKED) say(n->id, UIA_SelectionItem_ElementSelectedEventId);
        if (n->role == SWITCH) {
            Peer *p = peer(n->id);
            VARIANT a, b;
            number(&a, was->flags & CHECKED ? ToggleState_On : ToggleState_Off);
            number(&b, n->flags & CHECKED ? ToggleState_On : ToggleState_Off);
            if (p) { uia.property(&p->simple, UIA_ToggleToggleStatePropertyId, a, b); drop(p); }
        }
    }
    if (moved && focus) say(focus, UIA_AutomationFocusChangedEventId);
    free(old);
    free(before);
}

// What a screen reader wants written in the field it asked to type in; how long it is.
uint32_t rn_access_typed(uint16_t *out, uint64_t cap) {
    AcquireSRWLockShared(&lock);
    size_t n = tree.typed ? wcslen(tree.typed) : 0;
    if (n <= cap && n) memcpy(out, tree.typed, n * 2);
    ReleaseSRWLockShared(&lock);
    return (uint32_t)n;
}
