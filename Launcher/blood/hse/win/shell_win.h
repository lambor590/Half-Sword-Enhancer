#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

enum { HS_FOLDER, HS_OPEN, HS_SAVE };
enum { HS_DESKTOP, HS_PROGRAMS, HS_HERE };

// All answer with the length of what they left in `out`, or 0.

// Shows Windows' dialog for a folder or a file ending in `ext`, and waits for the player.
uint32_t hs_pick(uint64_t owner, uint32_t kind, const wchar_t *title, const wchar_t *name, const wchar_t *what, const wchar_t *ext, wchar_t *out, size_t cap);
// Makes a shortcut and tells where; with no `exe`, only where it would be.
// `name` is a whole path when `place` is HS_HERE.
uint32_t hs_link(uint32_t place, const wchar_t *name, const wchar_t *exe, const wchar_t *dir, const wchar_t *about, wchar_t *out, size_t cap);
uint32_t hs_ask(const wchar_t *name, const uint8_t *say, size_t len, uint8_t *out, size_t cap, uint32_t ms);
// Has a pipe for others to call through, or 0 if another program does.
uint64_t hs_first(const wchar_t *name);
uint32_t hs_hear(uint64_t pipe, uint8_t *out, size_t cap);
uint32_t hs_tell(const wchar_t *name, const uint8_t *say, size_t len);
// Premultiplied RGBA no larger than `most` a side, if it fits in `out`. Answers width << 16 | height.
uint32_t hs_picture(const uint8_t *data, size_t len, uint32_t most, uint8_t *out, size_t cap);
// The PNG inside the program's icon that is nearest to `side`.
uint32_t hs_icon(uint32_t side, uint8_t *out, size_t cap);
// Which Wine this is and on what, or nothing on Windows.
uint32_t hs_wine(uint8_t *out, size_t cap);
uint32_t hs_sign(uint64_t key, const uint8_t *hash, uint8_t *out, size_t cap);
uint32_t hs_seal(uint32_t open, const uint8_t *data, size_t len, const uint8_t *salt, size_t salt_len, uint8_t *out, size_t cap);
