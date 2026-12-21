// Kerosene addon ABI 1.x and the parts of ViceHook's C exports Overkill uses, declared for Overkill.
// Layouts follow Kerosene's include/kerosene_addon.h (ABI 1.2, MIT, ACDevkit and the Kerosene contributors)
// and ViceHook's sdk/inc/main.h and types.h (MIT, 0x000NULL). Overkill links to neither: ViceHook's
// functions are looked up at run time, and Kerosene hands its table to kerosene_addon_init.
#pragma once
#include <cstddef>
#include <cstdint>
#include <windows.h>

extern "C" {

// ---------------------------------------------------------------- Kerosene
#define KEROSENE_CALL __cdecl
typedef uint32_t KeroMenu; // 0 = none
typedef uint32_t KeroItem; // 0 = none
enum { KEROSENE_OK = 0, KEROSENE_UNSUPPORTED_ABI = 5 };
enum { KEROSENE_LOG_INFO = 0, KEROSENE_LOG_WARNING = 1, KEROSENE_LOG_ERROR = 2 };

struct KeroEventV1 { uint32_t size; uint32_t type; double time; const void* data; uint32_t data_size; };
typedef void (KEROSENE_CALL* KeroEventFn)(void* user, const KeroEventV1* event);
typedef void (KEROSENE_CALL* KeroTickFn)(void* user, double dt_seconds);
typedef void (KEROSENE_CALL* KeroActionFn)(void* user);
typedef void (KEROSENE_CALL* KeroToggleFn)(void* user, int32_t value);
typedef void (KEROSENE_CALL* KeroIntFn)(void* user, int32_t value);
typedef void (KEROSENE_CALL* KeroFloatFn)(void* user, float value);
typedef void (KEROSENE_CALL* KeroStringFn)(void* user, const char* value);
typedef void (KEROSENE_CALL* KeroTextFn)(void* user, char* out, uint32_t capacity);
typedef void (KEROSENE_CALL* KeroJobFn)(void* user);

struct KeroseneAddonInfoV1 {
    uint32_t size, abi_major, abi_minor, flags;
    char id[64 + 1];
    char name[96 + 1];
    char version[32 + 1];
};

struct KeroseneApiV1 {
    uint32_t size, abi_major, abi_minor, init_reason;
    uint32_t kerosene_major, kerosene_minor, kerosene_patch, game_build;
    const char* kerosene_version;
    void* context;
    int32_t(KEROSENE_CALL* register_tick)(void*, KeroTickFn, void*);
    int32_t(KEROSENE_CALL* unregister_addon)(void*);
    int32_t(KEROSENE_CALL* post_job)(void*, const char*, KeroJobFn, void*);
    KeroMenu(KEROSENE_CALL* menu_create)(void*, const char*);
    int32_t(KEROSENE_CALL* menu_set_visible)(void*, KeroMenu, int32_t);
    KeroItem(KEROSENE_CALL* add_action)(void*, KeroMenu, const char*, const char*, KeroActionFn, void*);
    KeroItem(KEROSENE_CALL* add_toggle)(void*, KeroMenu, const char*, const char*, int32_t, KeroToggleFn, void*);
    KeroItem(KEROSENE_CALL* add_int)(void*, KeroMenu, const char*, const char*, int32_t, int32_t, int32_t, int32_t, const char*, KeroIntFn, void*);
    KeroItem(KEROSENE_CALL* add_float)(void*, KeroMenu, const char*, const char*, float, float, float, float, const char*, KeroFloatFn, void*);
    KeroItem(KEROSENE_CALL* add_list)(void*, KeroMenu, const char*, const char*, const char* const*, uint32_t, int32_t, KeroIntFn, void*);
    KeroItem(KEROSENE_CALL* add_link)(void*, KeroMenu, const char*, const char*, KeroMenu);
    KeroItem(KEROSENE_CALL* add_info)(void*, KeroMenu, const char*, const char*, KeroTextFn, void*);
    int32_t(KEROSENE_CALL* item_set_label)(void*, KeroItem, const char*);
    int32_t(KEROSENE_CALL* item_set_badge)(void*, KeroItem, int32_t);
    int32_t(KEROSENE_CALL* item_set_toggle)(void*, KeroItem, int32_t);
    int32_t(KEROSENE_CALL* item_set_int)(void*, KeroItem, int32_t);
    int32_t(KEROSENE_CALL* item_set_float)(void*, KeroItem, float);
    int32_t(KEROSENE_CALL* item_set_list)(void*, KeroItem, int32_t);
    int32_t(KEROSENE_CALL* item_remove)(void*, KeroItem);
    void(KEROSENE_CALL* notify)(void*, const char*);
    void(KEROSENE_CALL* log)(void*, int32_t, const char*);
    // ABI 1.1
    int32_t(KEROSENE_CALL* subscribe)(void*, uint32_t, KeroEventFn, void*);
    int32_t(KEROSENE_CALL* unsubscribe)(void*, int32_t);
    int32_t(KEROSENE_CALL* menu_clear)(void*, KeroMenu);
    int32_t(KEROSENE_CALL* item_set_visible)(void*, KeroItem, int32_t);
    int32_t(KEROSENE_CALL* item_set_description)(void*, KeroItem, const char*);
    int32_t(KEROSENE_CALL* get_data_dir)(void*, char*, uint32_t);
    uint32_t(KEROSENE_CALL* get_state)(void*);
};
#define KEROSENE_API_HAS(api, field) ((api)->size >= offsetof(KeroseneApiV1, field) + sizeof((api)->field))

// ---------------------------------------------------------------- ViceHook (looked up with GetProcAddress)
struct VhPad { WORD buttons; BYTE leftTrigger, rightTrigger; SHORT thumbLX, thumbLY, thumbRX, thumbRY; };
#define VH_BLOCK_KEYBOARD 1u
#define VH_BLOCK_PAD_NAV 2u
}
