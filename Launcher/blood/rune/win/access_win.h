#pragma once
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>

bool rn_access_answer(uint64_t win, HWND h, WPARAM wp, LPARAM lp, LRESULT *out);
