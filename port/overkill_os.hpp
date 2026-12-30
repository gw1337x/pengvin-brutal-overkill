// What Overkill needs from the system: guarded access to the game's memory and code, overkill.ini, and the
// menu. Windows (a VISE plugin) here; Linux (a native PengVIn mod) in overkill_linux.hpp, with the same functions.
#pragma once

#ifndef _WIN32
#include "overkill_linux.hpp"
#else

#include <windows.h>
#include <tlhelp32.h>
#include <cstdint>
#include <cstring>

namespace overkill::os {

inline constexpr size_t kPathMax = MAX_PATH * 2;
inline constexpr bool kHasMenu = true; // a menu that can ask whether to apply hand edits to overkill.ini

inline bool same_text(const char* a, const char* b) { return _stricmp(a, b) == 0; }

inline bool safe_copy(void* dst, const void* src, size_t n)
{
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool safe_copy_original(void* dst, uintptr_t at, size_t n)
{
    return safe_copy(dst, reinterpret_cast<const void*>(at), n);
}

inline bool safe_write(uintptr_t at, const void* src, size_t n)
{
    __try {
        std::memcpy(reinterpret_cast<void*>(at), src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline uint32_t tick_ms() { return GetTickCount(); }
inline void sleep_ms(uint32_t ms) { Sleep(ms); }

// Calls a game function with up to three integer or pointer arguments. False if it faulted.
inline bool call_game(uintptr_t fn, uint64_t& ret, uint64_t a, uint64_t b = 0, uint64_t c = 0)
{
    __try {
        ret = reinterpret_cast<uint64_t(__fastcall*)(uint64_t, uint64_t, uint64_t)>(fn)(a, b, c);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// A copy of `n` bytes within reach of a 32-bit displacement from `site`, for the game to run or read.
inline void* place_near(uintptr_t site, const void* bytes, size_t n)
{
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;
    for (uintptr_t delta = gran; delta < 0x70000000ull; delta += gran * 16)
        for (int sign = 1; sign >= -1; sign -= 2) {
            uintptr_t hint = ((sign > 0) ? site + delta : site - delta) & ~(gran - 1);
            if (hint < 0x10000) continue;
            void* mem = VirtualAlloc(reinterpret_cast<void*>(hint), n, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (!mem) continue;
            const auto d = reinterpret_cast<intptr_t>(mem) - static_cast<intptr_t>(site);
            if (d > INT32_MIN / 2 && d < INT32_MAX / 2) {
                std::memcpy(mem, bytes, n);
                return mem;
            }
            VirtualFree(mem, 0, MEM_RELEASE);
        }
    return nullptr;
}

inline void* place_near_rw(uintptr_t site, const void* bytes, size_t n)
{
    return place_near(site, bytes, n);
}

// Writes 8 bytes over the game's code: with one store where they are aligned.
inline bool write_code(uintptr_t at, const void* bytes, const void* expected = nullptr)
{
    if (expected && std::memcmp(reinterpret_cast<const void*>(at), expected, 8) != 0) return false;
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(at), 8, PAGE_EXECUTE_READWRITE, &old)) return false;
    if (at % 8 == 0) {
        LONG64 value;
        std::memcpy(&value, bytes, 8);
        InterlockedExchange64(reinterpret_cast<volatile LONG64*>(at), value);
    } else {
        std::memcpy(reinterpret_cast<void*>(at), bytes, 8);
    }
    VirtualProtect(reinterpret_cast<void*>(at), 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(at), 8);
    return true;
}

inline bool write_code_n(uintptr_t at, const void* bytes, size_t n, const void* expected = nullptr)
{
    if (expected && std::memcmp(reinterpret_cast<const void*>(at), expected, n) != 0) return false;
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(at), n, PAGE_EXECUTE_READWRITE, &old)) return false;
    std::memcpy(reinterpret_cast<void*>(at), bytes, n);
    VirtualProtect(reinterpret_cast<void*>(at), n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(at), n);
    return true;
}

// Zeroes a byte of the game's data.
inline void clear_byte(uintptr_t at)
{
    uint8_t* p = reinterpret_cast<uint8_t*>(at);
    DWORD old = 0;
    if (VirtualProtect(p, 1, PAGE_READWRITE, &old)) { *p = 0; VirtualProtect(p, 1, old, &old); }
}

inline void ini_read(const char* section, const char* key, const char* def, char* out, size_t size, const char* path)
{
    GetPrivateProfileStringA(section, key, def, out, static_cast<DWORD>(size), path);
}
inline void ini_write(const char* section, const char* key, const char* value, const char* path)
{
    WritePrivateProfileStringA(section, key, value, path);
}
// The file's last write time; 0 if it is not there.
inline uint64_t file_stamp(const char* path)
{
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &a)) return 0;
    return (uint64_t(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime;
}

// vise-menu's extension getter (vise_menu_get_ext_v1), if it is loaded.
inline void* menu_getter(bool = false)
{
    HMODULE m = GetModuleHandleW(L"vise-menu.asi");
    return m ? reinterpret_cast<void*>(GetProcAddress(m, "vise_menu_get_ext_v1")) : nullptr;
}

} // namespace overkill::os
#endif
