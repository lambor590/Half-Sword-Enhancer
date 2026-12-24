#include "dwrite_c.h"
#include "rune_win.h"
#include <stdlib.h>
#include <string.h>

#define RELEASE(p) do { if (p) { (p)->lpVtbl->Release(p); (p) = NULL; } } while (0)

enum { MAX_FONTS = 128 };

typedef struct { IDWriteFont3 *font; IDWriteFontFace *face; DWRITE_FONT_METRICS metrics; } Font;

static struct {
    bool tried;
    IDWriteFactory3 *factory;
    IDWriteFontCollection *system;
    IDWriteTextAnalyzer *analyzer;
    IDWriteFontFallback *fallback;
    Font fonts[MAX_FONTS];
    uint32_t count;
} dw;

// The text system belongs to the UI thread, so nothing here locks.
static bool ready(void) {
    if (dw.tried) return dw.analyzer != NULL;
    dw.tried = true;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, &UI_IID_IDWriteFactory3, (IUnknown **)&dw.factory))) return false;
    dw.factory->lpVtbl->GetSystemFontCollection(dw.factory, &dw.system, FALSE);
    dw.factory->lpVtbl->GetSystemFontFallback(dw.factory, &dw.fallback);
    return dw.system && SUCCEEDED(dw.factory->lpVtbl->CreateTextAnalyzer(dw.factory, &dw.analyzer));
}

static const Font *font_of(uint32_t font) { return font && font <= dw.count ? &dw.fonts[font - 1] : NULL; }

static uint32_t keep(IDWriteFont *found) {
    Font f = {0};
    if (dw.count == MAX_FONTS || FAILED(found->lpVtbl->QueryInterface(found, &IID_Font3, (void **)&f.font))) return 0;
    for (uint32_t i = 0; i < dw.count; i++)
        if (f.font->lpVtbl->Equals(f.font, (IDWriteFont *)dw.fonts[i].font)) { RELEASE(f.font); return i + 1; }
    if (FAILED(found->lpVtbl->CreateFontFace(found, &f.face))) { RELEASE(f.font); return 0; }
    f.face->lpVtbl->GetMetrics(f.face, &f.metrics);
    dw.fonts[dw.count++] = f;
    return dw.count;
}

// The installed face of `family` (zero-terminated) nearest `weight`, or 0.
uint32_t rn_font_family(const uint16_t *family, uint32_t weight, uint32_t italic) {
    if (!ready()) return 0;
    UINT32 at = 0;
    BOOL exists = FALSE;
    if (FAILED(dw.system->lpVtbl->FindFamilyName(dw.system, (const WCHAR *)family, &at, &exists)) || !exists) return 0;
    IDWriteFontFamily *fam = NULL;
    IDWriteFont *font = NULL;
    uint32_t id = 0;
    if (SUCCEEDED(dw.system->lpVtbl->GetFontFamily(dw.system, at, &fam))
        && SUCCEEDED(fam->lpVtbl->GetFirstMatchingFont(fam, (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STRETCH_NORMAL, italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, &font)))
        id = keep(font);
    RELEASE(font);
    RELEASE(fam);
    return id;
}

uint32_t rn_font_covers(uint32_t font, uint32_t code) {
    const Font *f = font_of(font);
    UINT16 glyph = 0;
    return f && SUCCEEDED(f->face->lpVtbl->GetGlyphIndices(f->face, &code, 1, &glyph)) && glyph != 0;
}

void rn_font_reach(uint32_t font, float size, float *up, float *down) {
    const Font *f = font_of(font);
    if (!f) return;
    *up = f->metrics.ascent * size / f->metrics.designUnitsPerEm;
    *down = f->metrics.descent * size / f->metrics.designUnitsPerEm;
}

// The coverage of one glyph `phase` pixels right of a whole one, in `at` (left, top, width and
// height from the baseline) and `texels`. Returns 0 for one with nothing to draw or no room.
uint32_t rn_glyph(uint32_t font, uint32_t id, float size, float phase, int32_t *at, uint8_t *texels, uint64_t cap) {
    const Font *f = font_of(font);
    if (!f) return 0;
    UINT16 glyph = (UINT16)id;
    FLOAT advance = 0;
    DWRITE_GLYPH_OFFSET offset = {0};
    DWRITE_GLYPH_RUN run = {.fontFace = f->face, .fontEmSize = size, .glyphCount = 1, .glyphIndices = &glyph, .glyphAdvances = &advance, .glyphOffsets = &offset};
    IDWriteGlyphRunAnalysis *a = NULL;
    if (FAILED(dw.factory->lpVtbl->CreateGlyphRunAnalysis(dw.factory, &run, NULL, DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC, DWRITE_MEASURING_MODE_NATURAL,
            DWRITE_GRID_FIT_MODE_ENABLED, DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, phase, 0, &a))) return 0;
    RECT r = {0};
    a->lpVtbl->GetAlphaTextureBounds(a, DWRITE_TEXTURE_ALIASED_1x1, &r);
    uint64_t need = r.right > r.left && r.bottom > r.top ? (uint64_t)(r.right - r.left) * (uint64_t)(r.bottom - r.top) : 0;
    bool ok = need && need <= cap && SUCCEEDED(a->lpVtbl->CreateAlphaTexture(a, DWRITE_TEXTURE_ALIASED_1x1, &r, texels, (UINT32)need));
    RELEASE(a);
    at[0] = r.left; at[1] = r.top; at[2] = r.right - r.left; at[3] = r.bottom - r.top;
    return ok;
}

typedef struct { IDWriteTextAnalysisSource iface; const WCHAR *text; UINT32 len; } Source;

static HRESULT STDMETHODCALLTYPE src_query(IDWriteTextAnalysisSource *t, REFIID id, void **out) {
    if (IsEqualGUID(id, &IID_IUnknown) || IsEqualGUID(id, &UI_IID_IDWriteTextAnalysisSource)) { *out = t; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE src_ref(IDWriteTextAnalysisSource *t) { (void)t; return 1; }
static HRESULT STDMETHODCALLTYPE src_at(IDWriteTextAnalysisSource *t, UINT32 pos, const WCHAR **s, UINT32 *n) {
    Source *me = (Source *)t;
    *s = pos < me->len ? me->text + pos : NULL;
    *n = pos < me->len ? me->len - pos : 0;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE src_before(IDWriteTextAnalysisSource *t, UINT32 pos, const WCHAR **s, UINT32 *n) {
    Source *me = (Source *)t;
    bool any = pos && pos <= me->len;
    *s = any ? me->text : NULL;
    *n = any ? pos : 0;
    return S_OK;
}
static DWRITE_READING_DIRECTION STDMETHODCALLTYPE src_direction(IDWriteTextAnalysisSource *t) { (void)t; return DWRITE_READING_DIRECTION_LEFT_TO_RIGHT; }
static HRESULT STDMETHODCALLTYPE src_locale(IDWriteTextAnalysisSource *t, UINT32 pos, UINT32 *n, const WCHAR **s) {
    *s = L"";
    *n = ((Source *)t)->len - pos;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE src_numbers(IDWriteTextAnalysisSource *t, UINT32 pos, UINT32 *n, void **s) {
    *s = NULL;
    *n = ((Source *)t)->len - pos;
    return S_OK;
}
static const IDWriteTextAnalysisSourceVtbl src_table = {src_query, src_ref, src_ref, src_at, src_before, src_direction, src_locale, src_numbers};

typedef struct { IDWriteTextAnalysisSink iface; DWRITE_SCRIPT_ANALYSIS *scripts; uint8_t *breaks; UINT32 len; } Sink;

static HRESULT STDMETHODCALLTYPE sink_query(IDWriteTextAnalysisSink *t, REFIID id, void **out) {
    if (IsEqualGUID(id, &IID_IUnknown) || IsEqualGUID(id, &UI_IID_IDWriteTextAnalysisSink)) { *out = t; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE sink_ref(IDWriteTextAnalysisSink *t) { (void)t; return 1; }
static HRESULT STDMETHODCALLTYPE sink_script(IDWriteTextAnalysisSink *t, UINT32 pos, UINT32 n, const DWRITE_SCRIPT_ANALYSIS *s) {
    Sink *me = (Sink *)t;
    for (UINT32 i = pos; i < pos + n && i < me->len; i++) me->scripts[i] = *s;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_breaks(IDWriteTextAnalysisSink *t, UINT32 pos, UINT32 n, const void *b) {
    Sink *me = (Sink *)t;
    for (UINT32 i = 0; i < n && pos + i < me->len; i++) me->breaks[pos + i] = ((const uint8_t *)b)[i];
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_bidi(IDWriteTextAnalysisSink *t, UINT32 pos, UINT32 n, UINT8 wanted, UINT8 level) { (void)t; (void)pos; (void)n; (void)wanted; (void)level; return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_numbers(IDWriteTextAnalysisSink *t, UINT32 pos, UINT32 n, void *s) { (void)t; (void)pos; (void)n; (void)s; return S_OK; }
static const IDWriteTextAnalysisSinkVtbl sink_table = {sink_query, sink_ref, sink_ref, sink_script, sink_breaks, sink_bidi, sink_numbers};

// For each UTF-16 unit, 1 in `breaks` where a line may break before it.
uint32_t rn_text_breaks(const uint16_t *text, uint64_t len, uint8_t *breaks) {
    if (!ready() || !len || len > INT32_MAX) return 0;
    Source src = {{&src_table}, (const WCHAR *)text, (UINT32)len};
    Sink sink = {{&sink_table}, NULL, breaks, (UINT32)len};
    memset(breaks, 0, len);
    if (FAILED(dw.analyzer->lpVtbl->AnalyzeLineBreakpoints(dw.analyzer, &src.iface, 0, (UINT32)len, &sink.iface))) return 0;
    // DWRITE_LINE_BREAKPOINT packs the condition before in the low two bits: 1 is "can break".
    for (uint64_t i = 0; i < len; i++) breaks[i] = (breaks[i] & 3) == 1;
    return 1;
}

// The installed font that draws the start of `text` when the style's own fonts do not.
uint32_t rn_font_fallback(const uint16_t *text, uint64_t len, uint32_t weight, uint32_t italic) {
    if (!ready() || !dw.fallback || !len || len > INT32_MAX) return 0;
    Source src = {{&src_table}, (const WCHAR *)text, (UINT32)len};
    IDWriteFont *font = NULL;
    UINT32 n = 0;
    FLOAT scale = 1;
    if (FAILED(dw.fallback->lpVtbl->MapCharacters(dw.fallback, &src.iface, 0, (UINT32)len, dw.system, NULL, (DWRITE_FONT_WEIGHT)weight,
            italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, &n, &font, &scale))) return 0;
    uint32_t id = font ? keep(font) : 0;
    RELEASE(font);
    return id;
}

typedef struct { uint32_t tag, value; } Feature;
typedef struct { Feature *features; uint32_t count; } Features;

// Shapes `text` in one font of `size` pixels. Each glyph carries the first UTF-16 unit it came from.
// `plain` turns ligatures off; `tabular` asks for figures of one width. Returns the glyph count, or
// 0 when it fails or `cap` is too small.
uint32_t rn_text_shape(uint32_t font, float size, const uint16_t *text, uint64_t len, uint32_t plain, uint32_t tabular, RnGlyph *out, uint64_t cap) {
    const Font *f = font_of(font);
    if (!f || !len || len > 60000) return 0;
    UINT32 n = (UINT32)len, max = n * 3 / 2 + 16;
    DWRITE_SCRIPT_ANALYSIS *scripts = calloc(n, sizeof *scripts);
    UINT16 *map = malloc(n * sizeof *map), *ids = malloc(max * sizeof *ids);
    DWRITE_SHAPING_TEXT_PROPERTIES *tp = malloc(n * sizeof *tp);
    DWRITE_SHAPING_GLYPH_PROPERTIES *gp = malloc(max * sizeof *gp);
    FLOAT *adv = malloc(max * sizeof *adv);
    DWRITE_GLYPH_OFFSET *off = malloc(max * sizeof *off);
    uint32_t total = 0;
    if (!scripts || !map || !ids || !tp || !gp || !adv || !off) goto done;
    Source src = {{&src_table}, (const WCHAR *)text, n};
    Sink sink = {{&sink_table}, scripts, NULL, n};
    if (FAILED(dw.analyzer->lpVtbl->AnalyzeScript(dw.analyzer, &src.iface, 0, n, &sink.iface))) goto done;
    Feature list[5];
    uint32_t count = 0;
#define TAG(a, b, c, d) ((uint32_t)(d) << 24 | (uint32_t)(c) << 16 | (uint32_t)(b) << 8 | (uint32_t)(a))
    if (plain) {
        list[count++] = (Feature){TAG('l', 'i', 'g', 'a'), 0};
        list[count++] = (Feature){TAG('c', 'l', 'i', 'g'), 0};
        list[count++] = (Feature){TAG('c', 'a', 'l', 't'), 0};
        list[count++] = (Feature){TAG('d', 'l', 'i', 'g'), 0};
    }
    if (tabular) list[count++] = (Feature){TAG('t', 'n', 'u', 'm'), 1};
    Features set = {list, count};
    const void *sets[1] = {&set};
    for (UINT32 a = 0; a < n;) {
        UINT32 b = a + 1;
        while (b < n && !memcmp(&scripts[b], &scripts[a], sizeof *scripts)) b++;
        UINT32 made = 0, span = b - a;
        const void **with = count ? sets : NULL;
        HRESULT hr = dw.analyzer->lpVtbl->GetGlyphs(dw.analyzer, (const WCHAR *)text + a, span, f->face, FALSE, FALSE, &scripts[a], L"", NULL,
            with, count ? &span : NULL, count ? 1 : 0, max, map, tp, ids, gp, &made);
        if (FAILED(hr) || made > cap - total) { total = 0; goto done; }
        hr = dw.analyzer->lpVtbl->GetGlyphPlacements(dw.analyzer, (const WCHAR *)text + a, map, tp, span, ids, gp, made, f->face, size, FALSE, FALSE,
            &scripts[a], L"", with, count ? &span : NULL, count ? 1 : 0, adv, off);
        if (FAILED(hr)) { total = 0; goto done; }
        UINT32 unit = 0;
        for (UINT32 g = 0; g < made; g++) {
            while (unit + 1 < span && map[unit + 1] <= g) unit++;
            UINT32 first = unit;
            while (first && map[first - 1] == map[unit]) first--;
            out[total + g] = (RnGlyph){ids[g], a + first, adv[g], off[g].advanceOffset, off[g].ascenderOffset};
        }
        total += made;
        a = b;
    }
done:
    free(scripts); free(map); free(ids); free(tp); free(gp); free(adv); free(off);
    return total;
}
