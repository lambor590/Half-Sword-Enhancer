#include "shell_win.h"
#include <windows.h>
#include <bcrypt.h>
#include <ncrypt.h>
#include <dpapi.h>
#include <string.h>

uint32_t hs_sign(uint64_t key, const uint8_t *hash, uint8_t *out, size_t cap) {
    BCRYPT_PSS_PADDING_INFO pss = { BCRYPT_SHA256_ALGORITHM, 32 };
    DWORD n = 0;
    return NCryptSignHash((NCRYPT_KEY_HANDLE)key, &pss, (PBYTE)hash, 32, out, (DWORD)cap, &n, BCRYPT_PAD_PSS | NCRYPT_SILENT_FLAG) == ERROR_SUCCESS ? n : 0;
}

uint32_t hs_seal(uint32_t open, const uint8_t *data, size_t len, const uint8_t *salt, size_t salt_len, uint8_t *out, size_t cap) {
    DATA_BLOB in = { (DWORD)len, (BYTE *)data }, with = { (DWORD)salt_len, (BYTE *)salt }, got = { 0 };
    BOOL ok = open ? CryptUnprotectData(&in, NULL, &with, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &got)
                   : CryptProtectData(&in, L"Half Sword Enhancer closed-test state", &with, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &got);
    if (!ok || !got.pbData) return 0;
    uint32_t n = got.cbData <= cap ? got.cbData : 0;
    memcpy(out, got.pbData, n);
    SecureZeroMemory(got.pbData, got.cbData);
    LocalFree(got.pbData);
    return n;
}
