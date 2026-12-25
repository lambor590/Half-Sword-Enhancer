#pragma once
#include <stdint.h>

typedef struct RnGfx RnGfx;

// One instance, eight float4 attributes in device pixels; the layout the shader reads.
typedef struct {
    float rect[4], radii[4], fill[4], border[4], params[4], uv[4], clip[4], fade[4];
} RnInstance;

enum { RN_ATLAS_SIZE = 512, RN_IMAGES = 8, RN_TORCH_SEAL = 7 };

void     rn_gfx_warm(void);
// The HRESULT of what last failed on the way to a renderer.
uint32_t rn_gfx_error(void);
uint64_t rn_gfx_create(uint64_t hwnd, uint32_t w, uint32_t h);
// The name of the graphics card in use, and how long it is.
uint32_t rn_gfx_card(uint64_t gfx, uint16_t *out, uint64_t cap);
void     rn_gfx_destroy(uint64_t gfx);
uint32_t rn_gfx_resize(uint64_t gfx, uint32_t w, uint32_t h);
uint32_t rn_gfx_glyph(uint64_t gfx, uint32_t page, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t *texels);
uint32_t rn_gfx_image(uint64_t gfx, uint32_t slot, uint32_t w, uint32_t h, const uint8_t *rgba);
uint32_t rn_gfx_torch_luts(uint64_t gfx, const uint8_t *noise, const uint8_t *wood);
uint32_t rn_gfx_frame(uint64_t gfx, const RnInstance *list, uint32_t count, const float *torch, uint32_t torch_floats, uint32_t post, uint32_t calm);

// One shaped glyph, in pixels.
typedef struct { uint32_t id, unit; float advance, dx, dy; } RnGlyph;

uint32_t rn_font_family(const uint16_t *family, uint32_t weight, uint32_t italic);
uint32_t rn_font_covers(uint32_t font, uint32_t code);
uint32_t rn_font_fallback(const uint16_t *text, uint64_t len, uint32_t weight, uint32_t italic);
void rn_font_reach(uint32_t font, float size, float *up, float *down);
uint32_t rn_glyph(uint32_t font, uint32_t id, float size, float phase, int32_t *at, uint8_t *texels, uint64_t cap);
uint32_t rn_text_breaks(const uint16_t *text, uint64_t len, uint8_t *breaks);
uint32_t rn_text_shape(uint32_t font, float size, const uint16_t *text, uint64_t len, uint32_t plain, uint32_t tabular, RnGlyph *out, uint64_t cap);

// Something that happened to the window. `more` counts clicks.
typedef struct { uint32_t kind; int32_t a, b, c; uint32_t mods, more; } RnEvent;
// A part of the window, over those before it, by how it is taken hold of.
typedef struct { float at[4]; uint32_t kind; } RnZone;

enum { RN_MOVE = 1, RN_LEAVE, RN_DOWN, RN_UP, RN_LOST, RN_WHEEL, RN_KEY, RN_CHAR, RN_SIZE, RN_SCALE, RN_FOCUS, RN_SHOWN, RN_CLOSE, RN_END, RN_DRAG, RN_DROP, RN_TRAY, RN_ASK };
enum { RN_CENTER = 1, RN_MAXIMIZED = 2 };
enum { RN_DO_OPEN = 1, RN_DO_UNVEIL, RN_DO_HIDE, RN_DO_MINIMIZE, RN_DO_MAXIMIZE, RN_DO_TRAY, RN_DO_QUIT };

uint32_t rn_wine(void);
uint64_t rn_win_make(const uint16_t *title, int32_t x, int32_t y, uint32_t w, uint32_t h, uint32_t min_w, uint32_t min_h, uint32_t flags);
uint64_t rn_win_handle(uint64_t win);
uint32_t rn_win_dpi(uint64_t win);
void     rn_win_drop(uint64_t win);
void     rn_win_wait(uint64_t win, uint32_t ms);
void     rn_win_wake(uint64_t win);
void     rn_win_painted(uint64_t win);
uint32_t rn_win_next(uint64_t win, RnEvent *out);
void     rn_win_zones(uint64_t win, const RnZone *zones, uint64_t count);
void     rn_win_do(uint64_t win, uint32_t what, uint32_t arg);
void     rn_win_cursor(uint64_t win, uint32_t kind);
void     rn_win_caret(uint64_t win, int32_t x, int32_t y, int32_t h);
void     rn_win_tray(uint64_t win, uint32_t on, const uint16_t *tip, const uint16_t *menu);
void     rn_win_place(uint64_t win, int32_t *out);
uint32_t rn_win_files(uint64_t win, uint16_t *out, uint64_t cap);
uint32_t rn_clip_set(uint64_t win, const uint16_t *text, uint64_t len);
uint32_t rn_clip_get(uint64_t win, uint16_t *out, uint64_t cap);

// An element as a screen reader is told of it; names, values and helps are parts of one text.
typedef struct { uint64_t id; int32_t parent; uint32_t role, flags; float at[4]; uint32_t name, name_len, value, value_len, help, help_len, spare; } RnAccess;
uint32_t rn_access_on(void);
void     rn_access(const RnAccess *all, uint64_t count, const uint16_t *text, uint64_t len, uint64_t focus);
uint32_t rn_access_typed(uint16_t *out, uint64_t cap);
void     rn_win_ask(uint64_t win, int32_t verb, uint64_t id);
