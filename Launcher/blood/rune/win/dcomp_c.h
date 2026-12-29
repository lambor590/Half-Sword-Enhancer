// DirectComposition for C: the SDK's dcomp.h is C++ only. Slots nothing here calls are padding.
#pragma once
#include <windows.h>
#include <unknwn.h>

typedef struct DcDevice DcDevice;
typedef struct DcTarget DcTarget;
typedef struct DcVisual DcVisual;

typedef struct {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(DcDevice *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(DcDevice *);
    ULONG (STDMETHODCALLTYPE *Release)(DcDevice *);
    HRESULT (STDMETHODCALLTYPE *Commit)(DcDevice *);
    void *wait, *statistics;
    HRESULT (STDMETHODCALLTYPE *CreateTargetForHwnd)(DcDevice *, HWND, BOOL, DcTarget **);
    HRESULT (STDMETHODCALLTYPE *CreateVisual)(DcDevice *, DcVisual **);
} DcDeviceVtbl;
struct DcDevice { const DcDeviceVtbl *lpVtbl; };

typedef struct {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(DcTarget *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(DcTarget *);
    ULONG (STDMETHODCALLTYPE *Release)(DcTarget *);
    HRESULT (STDMETHODCALLTYPE *SetRoot)(DcTarget *, DcVisual *);
} DcTargetVtbl;
struct DcTarget { const DcTargetVtbl *lpVtbl; };

typedef struct {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(DcVisual *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(DcVisual *);
    ULONG (STDMETHODCALLTYPE *Release)(DcVisual *);
    void *before_content[12];
    HRESULT (STDMETHODCALLTYPE *SetContent)(DcVisual *, IUnknown *);
} DcVisualVtbl;
struct DcVisual { const DcVisualVtbl *lpVtbl; };

static const GUID IID_DcDevice = { 0xC37EA93A, 0xE7AA, 0x450D, { 0xB1, 0x6F, 0x97, 0x46, 0xCB, 0x04, 0x07, 0xF3 } };
STDAPI DCompositionCreateDevice(IUnknown *dxgi, REFIID iid, void **out);
