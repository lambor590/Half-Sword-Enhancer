// DirectWrite for C. Microsoft's headers are C++ only.
//
// Adapted from Blood's pkg/ui/win/dwrite_c.h:
//
// MIT License. Copyright (c) 2026 Anomaly
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
// associated documentation files (the "Software"), to deal in the Software without restriction,
// including without limitation the rights to use, copy, modify, merge, publish, distribute,
// sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all copies or
// substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
// NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
// NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
// DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT
// OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
#pragma once
#include <windows.h>
#include <unknwn.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { DWRITE_FACTORY_TYPE_SHARED = 0 } DWRITE_FACTORY_TYPE;
typedef INT32 DWRITE_FONT_WEIGHT;
typedef enum { DWRITE_FONT_STRETCH_NORMAL = 5 } DWRITE_FONT_STRETCH;
typedef enum { DWRITE_FONT_STYLE_NORMAL = 0, DWRITE_FONT_STYLE_ITALIC = 2 } DWRITE_FONT_STYLE;
typedef enum { DWRITE_MEASURING_MODE_NATURAL = 0 } DWRITE_MEASURING_MODE;
typedef enum { DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC = 5 } DWRITE_RENDERING_MODE1;
typedef enum { DWRITE_GRID_FIT_MODE_ENABLED = 2 } DWRITE_GRID_FIT_MODE;
typedef enum { DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE = 1 } DWRITE_TEXT_ANTIALIAS_MODE;
typedef enum { DWRITE_TEXTURE_ALIASED_1x1 = 0 } DWRITE_TEXTURE_TYPE;
typedef enum { DWRITE_READING_DIRECTION_LEFT_TO_RIGHT = 0 } DWRITE_READING_DIRECTION;
typedef INT32 DWRITE_SCRIPT_SHAPES;

typedef struct DWRITE_FONT_METRICS {
    UINT16 designUnitsPerEm;
    UINT16 ascent;
    UINT16 descent;
    INT16  lineGap;
    UINT16 capHeight;
    UINT16 xHeight;
    INT16  underlinePosition;
    UINT16 underlineThickness;
    INT16  strikethroughPosition;
    UINT16 strikethroughThickness;
} DWRITE_FONT_METRICS;

typedef struct DWRITE_GLYPH_OFFSET {
    FLOAT advanceOffset;
    FLOAT ascenderOffset;
} DWRITE_GLYPH_OFFSET;

typedef struct DWRITE_MATRIX {
    FLOAT m11;
    FLOAT m12;
    FLOAT m21;
    FLOAT m22;
    FLOAT dx;
    FLOAT dy;
} DWRITE_MATRIX;

typedef struct DWRITE_SCRIPT_ANALYSIS {
    UINT16               script;
    DWRITE_SCRIPT_SHAPES shapes;
} DWRITE_SCRIPT_ANALYSIS;

typedef struct DWRITE_SHAPING_TEXT_PROPERTIES {
    UINT16 bits;
} DWRITE_SHAPING_TEXT_PROPERTIES;

typedef struct DWRITE_SHAPING_GLYPH_PROPERTIES {
    UINT16 bits;
} DWRITE_SHAPING_GLYPH_PROPERTIES;

typedef struct IDWriteFontFace IDWriteFontFace;
typedef struct IDWriteFont IDWriteFont;
typedef struct IDWriteFontFamily IDWriteFontFamily;
typedef struct IDWriteFontCollection IDWriteFontCollection;
typedef struct IDWriteFontFallback IDWriteFontFallback;
typedef struct IDWriteGlyphRunAnalysis IDWriteGlyphRunAnalysis;
typedef struct IDWriteTextAnalysisSource IDWriteTextAnalysisSource;
typedef struct IDWriteTextAnalysisSink IDWriteTextAnalysisSink;
typedef struct IDWriteTextAnalyzer IDWriteTextAnalyzer;
typedef struct IDWriteFactory3 IDWriteFactory3;

typedef struct DWRITE_GLYPH_RUN {
    IDWriteFontFace           *fontFace;
    FLOAT                      fontEmSize;
    UINT32                     glyphCount;
    const UINT16              *glyphIndices;
    const FLOAT               *glyphAdvances;
    const DWRITE_GLYPH_OFFSET *glyphOffsets;
    BOOL                       isSideways;
    UINT32                     bidiLevel;
} DWRITE_GLYPH_RUN;

static const GUID UI_IID_IDWriteFactory3 = {
    0x9A1B41C3, 0xD3BB, 0x466A, { 0x87, 0xFC, 0xFE, 0x67, 0x55, 0x6A, 0x3B, 0x65 }
};
static const GUID UI_IID_IDWriteTextAnalysisSource = {
    0x688E1A58, 0x5094, 0x47C8, { 0xAD, 0xC8, 0xFB, 0xCE, 0xA6, 0x0A, 0xE9, 0x2B }
};
static const GUID UI_IID_IDWriteTextAnalysisSink = {
    0x5810CD44, 0x0CA0, 0x4701, { 0xB3, 0xFA, 0xBE, 0xC5, 0x18, 0x2A, 0xE4, 0xF6 }
};

#define DW_IUNKNOWN_VTBL(T) \
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(T *This, REFIID riid, void **ppv); \
    ULONG   (STDMETHODCALLTYPE *AddRef)(T *This); \
    ULONG   (STDMETHODCALLTYPE *Release)(T *This)

typedef struct IDWriteFontFaceVtbl {
    DW_IUNKNOWN_VTBL(IDWriteFontFace);
    void *gap0[5];
    void (STDMETHODCALLTYPE *GetMetrics)(IDWriteFontFace *This, DWRITE_FONT_METRICS *m);
    void *gap1[2];
    HRESULT (STDMETHODCALLTYPE *GetGlyphIndices)(IDWriteFontFace *This, const UINT32 *cps, UINT32 n, UINT16 *out);
} IDWriteFontFaceVtbl;
struct IDWriteFontFace { const IDWriteFontFaceVtbl *lpVtbl; };

typedef struct IDWriteFontVtbl {
    DW_IUNKNOWN_VTBL(IDWriteFont);
    void *gap0[8];
    void (STDMETHODCALLTYPE *GetMetrics)(IDWriteFont *This, DWRITE_FONT_METRICS *m);
    void *gap1[1];
    HRESULT (STDMETHODCALLTYPE *CreateFontFace)(IDWriteFont *This, IDWriteFontFace **out);
} IDWriteFontVtbl;
struct IDWriteFont { const IDWriteFontVtbl *lpVtbl; };

typedef struct IDWriteFontFamilyVtbl {
    DW_IUNKNOWN_VTBL(IDWriteFontFamily);
    void *gap0[4];
    HRESULT (STDMETHODCALLTYPE *GetFirstMatchingFont)(IDWriteFontFamily *This, DWRITE_FONT_WEIGHT w, DWRITE_FONT_STRETCH s, DWRITE_FONT_STYLE st, IDWriteFont **out);
} IDWriteFontFamilyVtbl;
struct IDWriteFontFamily { const IDWriteFontFamilyVtbl *lpVtbl; };

typedef struct IDWriteFontCollectionVtbl {
    DW_IUNKNOWN_VTBL(IDWriteFontCollection);
    void *gap0[1];
    HRESULT (STDMETHODCALLTYPE *GetFontFamily)(IDWriteFontCollection *This, UINT32 index, IDWriteFontFamily **out);
    HRESULT (STDMETHODCALLTYPE *FindFamilyName)(IDWriteFontCollection *This, const WCHAR *name, UINT32 *index, BOOL *exists);
} IDWriteFontCollectionVtbl;
struct IDWriteFontCollection { const IDWriteFontCollectionVtbl *lpVtbl; };

typedef struct IDWriteGlyphRunAnalysisVtbl {
    DW_IUNKNOWN_VTBL(IDWriteGlyphRunAnalysis);
    HRESULT (STDMETHODCALLTYPE *GetAlphaTextureBounds)(IDWriteGlyphRunAnalysis *This, DWRITE_TEXTURE_TYPE tt, RECT *bounds);
    HRESULT (STDMETHODCALLTYPE *CreateAlphaTexture)(IDWriteGlyphRunAnalysis *This, DWRITE_TEXTURE_TYPE tt, const RECT *bounds, BYTE *buf, UINT32 size);
} IDWriteGlyphRunAnalysisVtbl;
struct IDWriteGlyphRunAnalysis { const IDWriteGlyphRunAnalysisVtbl *lpVtbl; };

typedef struct IDWriteTextAnalysisSourceVtbl {
    DW_IUNKNOWN_VTBL(IDWriteTextAnalysisSource);
    HRESULT (STDMETHODCALLTYPE *GetTextAtPosition)(IDWriteTextAnalysisSource *This, UINT32 pos, const WCHAR **str, UINT32 *len);
    HRESULT (STDMETHODCALLTYPE *GetTextBeforePosition)(IDWriteTextAnalysisSource *This, UINT32 pos, const WCHAR **str, UINT32 *len);
    DWRITE_READING_DIRECTION (STDMETHODCALLTYPE *GetParagraphReadingDirection)(IDWriteTextAnalysisSource *This);
    HRESULT (STDMETHODCALLTYPE *GetLocaleName)(IDWriteTextAnalysisSource *This, UINT32 pos, UINT32 *len, const WCHAR **locale);
    HRESULT (STDMETHODCALLTYPE *GetNumberSubstitution)(IDWriteTextAnalysisSource *This, UINT32 pos, UINT32 *len, void **sub);
} IDWriteTextAnalysisSourceVtbl;
struct IDWriteTextAnalysisSource { const IDWriteTextAnalysisSourceVtbl *lpVtbl; };

typedef struct IDWriteTextAnalysisSinkVtbl {
    DW_IUNKNOWN_VTBL(IDWriteTextAnalysisSink);
    HRESULT (STDMETHODCALLTYPE *SetScriptAnalysis)(IDWriteTextAnalysisSink *This, UINT32 pos, UINT32 len, const DWRITE_SCRIPT_ANALYSIS *sa);
    HRESULT (STDMETHODCALLTYPE *SetLineBreakpoints)(IDWriteTextAnalysisSink *This, UINT32 pos, UINT32 len, const void *bp);
    HRESULT (STDMETHODCALLTYPE *SetBidiLevel)(IDWriteTextAnalysisSink *This, UINT32 pos, UINT32 len, UINT8 expl, UINT8 res);
    HRESULT (STDMETHODCALLTYPE *SetNumberSubstitution)(IDWriteTextAnalysisSink *This, UINT32 pos, UINT32 len, void *sub);
} IDWriteTextAnalysisSinkVtbl;
struct IDWriteTextAnalysisSink { const IDWriteTextAnalysisSinkVtbl *lpVtbl; };

typedef struct IDWriteTextAnalyzerVtbl {
    DW_IUNKNOWN_VTBL(IDWriteTextAnalyzer);
    HRESULT (STDMETHODCALLTYPE *AnalyzeScript)(IDWriteTextAnalyzer *This, IDWriteTextAnalysisSource *src, UINT32 pos, UINT32 len, IDWriteTextAnalysisSink *sink);
    void *gap0[2];
    HRESULT (STDMETHODCALLTYPE *AnalyzeLineBreakpoints)(IDWriteTextAnalyzer *This, IDWriteTextAnalysisSource *src, UINT32 pos, UINT32 len, IDWriteTextAnalysisSink *sink);
    HRESULT (STDMETHODCALLTYPE *GetGlyphs)(IDWriteTextAnalyzer *This, const WCHAR *text, UINT32 text_len, IDWriteFontFace *face, BOOL is_sideways, BOOL is_rtl, const DWRITE_SCRIPT_ANALYSIS *sa, const WCHAR *locale, void *num_sub, const void **features, const UINT32 *feat_lens, UINT32 feat_ranges, UINT32 max_glyphs, UINT16 *cluster_map, DWRITE_SHAPING_TEXT_PROPERTIES *text_props, UINT16 *glyph_indices, DWRITE_SHAPING_GLYPH_PROPERTIES *glyph_props, UINT32 *actual_glyphs);
    HRESULT (STDMETHODCALLTYPE *GetGlyphPlacements)(IDWriteTextAnalyzer *This, const WCHAR *text, const UINT16 *cluster_map, DWRITE_SHAPING_TEXT_PROPERTIES *text_props, UINT32 text_len, const UINT16 *glyph_indices, const DWRITE_SHAPING_GLYPH_PROPERTIES *glyph_props, UINT32 glyph_count, IDWriteFontFace *face, FLOAT font_em_size, BOOL is_sideways, BOOL is_rtl, const DWRITE_SCRIPT_ANALYSIS *sa, const WCHAR *locale, const void **features, const UINT32 *feat_lens, UINT32 feat_ranges, FLOAT *glyph_advances, DWRITE_GLYPH_OFFSET *glyph_offsets);
} IDWriteTextAnalyzerVtbl;
struct IDWriteTextAnalyzer { const IDWriteTextAnalyzerVtbl *lpVtbl; };

typedef struct IDWriteFontFallbackVtbl {
    DW_IUNKNOWN_VTBL(IDWriteFontFallback);
    HRESULT (STDMETHODCALLTYPE *MapCharacters)(IDWriteFontFallback *This, IDWriteTextAnalysisSource *src, UINT32 pos, UINT32 len, IDWriteFontCollection *base_col, const WCHAR *base_family, DWRITE_FONT_WEIGHT weight, DWRITE_FONT_STYLE style, DWRITE_FONT_STRETCH stretch, UINT32 *mapped_len, IDWriteFont **mapped_font, FLOAT *scale);
} IDWriteFontFallbackVtbl;
struct IDWriteFontFallback { const IDWriteFontFallbackVtbl *lpVtbl; };

typedef struct IDWriteFactory3Vtbl {
    DW_IUNKNOWN_VTBL(IDWriteFactory3);
    HRESULT (STDMETHODCALLTYPE *GetSystemFontCollection)(IDWriteFactory3 *This, IDWriteFontCollection **col, BOOL check_updates);
    void *gap0[17];
    HRESULT (STDMETHODCALLTYPE *CreateTextAnalyzer)(IDWriteFactory3 *This, IDWriteTextAnalyzer **out);
    void *gap1[4];
    HRESULT (STDMETHODCALLTYPE *GetSystemFontFallback)(IDWriteFactory3 *This, IDWriteFontFallback **out);
    void *gap2[4];
    HRESULT (STDMETHODCALLTYPE *CreateGlyphRunAnalysis)(IDWriteFactory3 *This, const DWRITE_GLYPH_RUN *run, const DWRITE_MATRIX *transform, DWRITE_RENDERING_MODE1 rendering_mode, DWRITE_MEASURING_MODE measuring_mode, DWRITE_GRID_FIT_MODE grid_fit_mode, DWRITE_TEXT_ANTIALIAS_MODE antialias_mode, FLOAT baseline_x, FLOAT baseline_y, IDWriteGlyphRunAnalysis **out);
} IDWriteFactory3Vtbl;
struct IDWriteFactory3 { const IDWriteFactory3Vtbl *lpVtbl; };

typedef struct IDWriteFont3 IDWriteFont3;
typedef struct IDWriteFont3Vtbl {
    DW_IUNKNOWN_VTBL(IDWriteFont3);
    void *gap0[17];
    BOOL (STDMETHODCALLTYPE *Equals)(IDWriteFont3 *This, IDWriteFont *font);
} IDWriteFont3Vtbl;
struct IDWriteFont3 { const IDWriteFont3Vtbl *lpVtbl; };
static const GUID IID_Font3 = {0x29748ED6, 0x8C9C, 0x4A6A, {0xBE, 0x0B, 0xD9, 0x12, 0xE8, 0x53, 0x89, 0x44}};

HRESULT WINAPI DWriteCreateFactory(DWRITE_FACTORY_TYPE factoryType, REFIID iid, IUnknown **factory);
