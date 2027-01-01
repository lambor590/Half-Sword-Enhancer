#pragma once

#define HSE_VERSION_MAJOR 0
#define HSE_VERSION_MINOR 6
#define HSE_VERSION_PATCH 2
#define HSE_VERSION_BUILD 0

#define HSE_STR_EXPAND(x) #x
#define HSE_STR(x) HSE_STR_EXPAND(x)

#define HSE_VERSION HSE_STR(HSE_VERSION_MAJOR) "." HSE_STR(HSE_VERSION_MINOR) "." HSE_STR(HSE_VERSION_PATCH)
#define HSE_VERSION_RC         \
    HSE_STR(HSE_VERSION_MAJOR) \
    "." HSE_STR(HSE_VERSION_MINOR) "." HSE_STR(HSE_VERSION_PATCH) "." HSE_STR(HSE_VERSION_BUILD)

#define HSE_TARGET_BUILD "++Halfsword+Main-CL-2705"
// The game executable's PE TimeDateStamp and SizeOfImage: every fixed game address holds only for this one.
#define HSE_TARGET_IMAGE_TIMESTAMP 0x8EFA1229u
#define HSE_TARGET_IMAGE_SIZE 0x9712000u
