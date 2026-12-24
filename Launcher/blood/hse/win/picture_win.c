#include "shell_win.h"
#include <windows.h>
#include <wincodec.h>

#define LARGEST 16384u

static HRESULT draw(IWICImagingFactory *wic, IWICBitmapFrameDecode *frame, uint32_t w, uint32_t h, uint8_t *out) {
    IWICBitmapSource *laid = NULL, *turned = NULL;
    IWICBitmapScaler *scaled = NULL;
    HRESULT hr = WICConvertBitmapSource(&GUID_WICPixelFormat32bppPBGRA, (IWICBitmapSource *)frame, &laid);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateBitmapScaler(wic, &scaled);
    if (SUCCEEDED(hr)) hr = IWICBitmapScaler_Initialize(scaled, laid, w, h, WICBitmapInterpolationModeFant);
    if (SUCCEEDED(hr)) hr = WICConvertBitmapSource(&GUID_WICPixelFormat32bppPRGBA, (IWICBitmapSource *)scaled, &turned);
    if (SUCCEEDED(hr)) hr = IWICBitmapSource_CopyPixels(turned, NULL, w * 4, w * h * 4, out);
    if (turned) IWICBitmapSource_Release(turned);
    if (scaled) IWICBitmapScaler_Release(scaled);
    if (laid) IWICBitmapSource_Release(laid);
    return hr;
}

uint32_t hs_picture(const uint8_t *data, size_t len, uint32_t most, uint8_t *out, size_t cap) {
    if (len > UINT32_MAX) return 0;
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IWICImagingFactory *wic = NULL;
    IWICStream *stream = NULL;
    IWICBitmapDecoder *file = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    UINT w = 0, h = 0;
    HRESULT hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&wic);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateStream(wic, &stream);
    if (SUCCEEDED(hr)) hr = IWICStream_InitializeFromMemory(stream, (BYTE *)data, (DWORD)len);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateDecoderFromStream(wic, (IStream *)stream, NULL, WICDecodeMetadataCacheOnDemand, &file);
    if (SUCCEEDED(hr)) hr = IWICBitmapDecoder_GetFrame(file, 0, &frame);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameDecode_GetSize(frame, &w, &h);
    if (SUCCEEDED(hr) && (!w || !h || w > LARGEST || h > LARGEST)) hr = E_INVALIDARG;
    if (SUCCEEDED(hr)) {
        uint32_t side = w > h ? w : h;
        if (side > most) {
            w = max(w * most / side, 1);
            h = max(h * most / side, 1);
        }
        if (cap >= (size_t)w * h * 4) hr = draw(wic, frame, w, h, out);
    }
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (file) IWICBitmapDecoder_Release(file);
    if (stream) IWICStream_Release(stream);
    if (wic) IWICImagingFactory_Release(wic);
    if (SUCCEEDED(com)) CoUninitialize();
    return SUCCEEDED(hr) ? w << 16 | h : 0;
}

uint32_t hs_icon(uint32_t side, uint8_t *out, size_t cap) {
    HRSRC group = FindResourceW(NULL, MAKEINTRESOURCEW(1), RT_GROUP_ICON);
    if (!group) return 0;
    int id = LookupIconIdFromDirectoryEx(LockResource(LoadResource(NULL, group)), TRUE, (int)side, (int)side, 0);
    HRSRC at = FindResourceW(NULL, MAKEINTRESOURCEW(id), RT_ICON);
    if (!at) return 0;
    uint32_t n = SizeofResource(NULL, at);
    if (n <= cap) memcpy(out, LockResource(LoadResource(NULL, at)), n);
    return n;
}
