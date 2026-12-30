// overkill_os.hpp for Linux, where Overkill is a native mod for PengVIn: the game's memory and code are reached
// through the mod host, whose calls are guarded (a fault comes back as `false`) and use the game's own calling
// convention. overkill_pengvin.cpp sets `host` before anything here is used.
#pragma once

#include <dlfcn.h>
#include <link.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace overkill::pengvin {

// The part of PengVIn's mod ABI v1 that Overkill uses. The ABI only ever grows at the end; what is skipped is
// kept as reserved space.
inline constexpr uint32_t kAbiVersion = 1;

struct Text { const char* data; size_t len; };

struct Host {
    uint32_t abi_version, size;
    uintptr_t title_base;
    uint32_t title_image_size, title_timestamp;
    Text mod_id, data_dir;
    uintptr_t ctx;
    void (*log)(uintptr_t ctx, uint8_t level, Text line); // 0 error, 1 warning, 2 info, 3 debug
    void (*toast)(uintptr_t ctx, Text line, uint32_t ms);
    uint8_t actions[16];
    struct {
        uintptr_t ctx;
        uint32_t (*register_bool)(uintptr_t ctx, Text key, Text label, Text desc, bool def,
                                  void (*on_change)(uintptr_t, uint32_t, bool), uintptr_t user);
        uint32_t (*register_int)(uintptr_t ctx, Text key, Text label, Text desc, int64_t def,
                                 int64_t min, int64_t max, int64_t step,
                                 void (*on_change)(uintptr_t, uint32_t, int64_t), uintptr_t user);
        uint32_t (*register_float)(uintptr_t ctx, Text key, Text label, Text desc, double def,
                                   double min, double max, double step,
                                   void (*on_change)(uintptr_t, uint32_t, double), uintptr_t user);
        uint32_t (*register_choice)(uintptr_t ctx, Text key, Text label, Text desc,
                                    const Text* options, size_t option_count, uint32_t default_index,
                                    void (*on_change)(uintptr_t, uint32_t, uint32_t), uintptr_t user);
        uintptr_t register_button;
        bool (*get_bool)(uintptr_t ctx, uint32_t id);
        bool (*set_bool)(uintptr_t ctx, uint32_t id, bool val);
        int64_t (*get_int)(uintptr_t ctx, uint32_t id);
        bool (*set_int)(uintptr_t ctx, uint32_t id, int64_t val);
        double (*get_float)(uintptr_t ctx, uint32_t id);
        bool (*set_float)(uintptr_t ctx, uint32_t id, double val);
        uint32_t (*get_choice)(uintptr_t ctx, uint32_t id);
        bool (*set_choice)(uintptr_t ctx, uint32_t id, uint32_t val);
    } config;
    struct {
        uintptr_t resolve, exists;
        bool (*invoke)(uint64_t hash, const uint64_t* args, size_t argc, uint64_t* ret, size_t retc);
        uintptr_t script_thread[2];
    } natives;
    struct {
        bool (*read)(uintptr_t at, uint8_t* out, size_t n);
        bool (*write)(uintptr_t at, const uint8_t* bytes, size_t n);
        uintptr_t is_readable, find_pattern;
        bool (*call_win64)(uintptr_t fn, const uint64_t* args, size_t argc, uint64_t* rax, uint32_t* signal);
        uintptr_t threads[2];
    } memory;
    struct {
        uintptr_t staged_and_detours[7];
        uintptr_t (*alloc_near_stub)(const uint8_t* bytes, size_t n);
    } hooks;
    uint8_t input_audio_events_world[336];
    Text mod_dir;
    uint8_t actions_ext[32];
    struct {
        uintptr_t ctx, guarded_and_observers[4];
        bool (*patch_live)(uintptr_t ctx, uintptr_t at, const uint8_t* expected, const uint8_t* bytes, size_t n);
        uintptr_t output_size;
    } memory_ext;
};
static_assert(offsetof(Host, log) == 64 && offsetof(Host, config) == 96 && offsetof(Host, natives) == 208 &&
              offsetof(Host, memory) == 248 && offsetof(Host, hooks) == 304 && offsetof(Host, mod_dir) == 704 &&
              offsetof(Host, memory_ext) == 752 && sizeof(Host) == 808);

inline const Host* host = nullptr;

} // namespace overkill::pengvin

namespace overkill::os {

using pengvin::host;

inline constexpr size_t kPathMax = 4096;
inline constexpr bool kHasMenu = true; // VISE menu is available when libvise.so is loaded alongside this mod

inline bool same_text(const char* a, const char* b) { return strcasecmp(a, b) == 0; }

inline bool safe_copy(void* dst, const void* src, size_t n)
{
    return host->memory.read(reinterpret_cast<uintptr_t>(src), static_cast<uint8_t*>(dst), n);
}

// Reads relocated original title bytes from disk via PengVIn ABI v1.6 detours_more.original_bytes when available,
// so build-signature checks still pass if another mod (e.g. Enhanced Gore) detours the same function prologue.
inline bool safe_copy_original(void* dst, uintptr_t at, size_t n)
{
    struct DetoursMore {
        uintptr_t ctx;
        bool (*original_bytes)(uintptr_t ctx, uintptr_t target, uint8_t* out, size_t len);
    };
    constexpr size_t kDetoursMoreOffset = 1560;
    if (host && host->size >= kDetoursMoreOffset + sizeof(DetoursMore)) {
        const auto* dm = reinterpret_cast<const DetoursMore*>(reinterpret_cast<const uint8_t*>(host) + kDetoursMoreOffset);
        if (dm->original_bytes && dm->original_bytes(dm->ctx, at, static_cast<uint8_t*>(dst), n)) return true;
    }
    return safe_copy(dst, reinterpret_cast<const void*>(at), n);
}

inline bool safe_write(uintptr_t at, const void* src, size_t n)
{
    return host->memory.write(at, static_cast<const uint8_t*>(src), n);
}

inline uint32_t tick_ms()
{
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint32_t>(uint64_t(ts.tv_sec) * 1000ull + uint64_t(ts.tv_nsec) / 1000000ull);
}

inline void sleep_ms(uint32_t ms)
{
    struct timespec ts{static_cast<time_t>(ms / 1000u), static_cast<long>((ms % 1000u) * 1000000u)};
    nanosleep(&ts, nullptr);
}

inline bool call_game(uintptr_t fn, uint64_t& ret, uint64_t a, uint64_t b = 0, uint64_t c = 0)
{
    const uint64_t args[3] = {a, b, c};
    uint32_t signal = 0;
    return host->memory.call_win64(fn, args, 3, &ret, &signal);
}

inline void* place_near(uintptr_t, const void* bytes, size_t n)
{
    return reinterpret_cast<void*>(host->hooks.alloc_near_stub(static_cast<const uint8_t*>(bytes), n));
}

// Allocates a PengVIn-owned page within +/-2 GiB of the title image via alloc_near_stub (dedicated
// 64 KiB-aligned reservation), then switches it to RW (non-exec) so fine_time can toggle its timestep
// with a single float store instead of live-patching code during gameplay.
inline void* place_near_rw(uintptr_t site, const void* bytes, size_t n)
{
    void* p = place_near(site, bytes, n);
    if (!p) return nullptr;
    const long ps = sysconf(_SC_PAGESIZE);
    const size_t page_sz = ps > 0 ? static_cast<size_t>(ps) : 4096u;
    const size_t len = (n + page_sz - 1) & ~(page_sz - 1);
    return mprotect(p, len, PROT_READ | PROT_WRITE) == 0 ? p : nullptr;
}

inline bool write_code(uintptr_t at, const void* bytes, const void* expected = nullptr)
{
    return host->memory_ext.patch_live(host->memory_ext.ctx, at, static_cast<const uint8_t*>(expected),
                                       static_cast<const uint8_t*>(bytes), 8);
}

inline bool write_code_n(uintptr_t at, const void* bytes, size_t n, const void* expected = nullptr)
{
    return host->memory_ext.patch_live(host->memory_ext.ctx, at, static_cast<const uint8_t*>(expected),
                                       static_cast<const uint8_t*>(bytes), n);
}

inline void clear_byte(uintptr_t at)
{
    const uint8_t zero = 0;
    host->memory.write(at, &zero, 1);
}

inline uint64_t file_stamp(const char* path)
{
    struct stat st{};
    if (stat(path, &st) != 0) return 0;
    return uint64_t(st.st_mtim.tv_sec) * 1000000000ull + uint64_t(st.st_mtim.tv_nsec);
}

// The Windows ini calls: section and key names in any case, values trimmed and unquoted, a write changes only
// its own line. The file is kept in memory until its time changes: reading the settings asks for every key.
class Ini {
public:
    const std::string* find(std::string_view section, std::string_view key)
    {
        const auto at = locate(section, key);
        return at.line < lines_.size() && at.found ? &(value_ = value_of(lines_[at.line])) : nullptr;
    }
    void set(std::string_view section, std::string_view key, std::string_view value)
    {
        const auto at = locate(section, key);
        std::string line = std::string(key) + "=" + std::string(value);
        if (at.found) lines_[at.line] = line;
        else if (at.section) lines_.insert(lines_.begin() + ptrdiff_t(at.line), line);
        else {
            lines_.push_back("[" + std::string(section) + "]");
            lines_.push_back(line);
        }
    }
    static Ini& open(const char* path)
    {
        static Ini ini;
        const uint64_t now = file_stamp(path);
        if (ini.path_ == path && ini.stamp_ == now) return ini;
        ini.path_ = path;
        ini.stamp_ = now;
        ini.lines_.clear();
        std::ifstream in(path);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            ini.lines_.push_back(line);
        }
        return ini;
    }
    void save()
    {
        // whole or not at all: the game may be closed at any moment
        const std::string part = path_ + ".new";
        {
            std::ofstream out(part, std::ios::trunc);
            for (const auto& line : lines_) out << line << '\n';
            if (!out.flush()) { std::remove(part.c_str()); return; }
        }
        if (std::rename(part.c_str(), path_.c_str()) == 0) stamp_ = file_stamp(path_.c_str());
    }

private:
    struct Where { size_t line; bool section, found; };

    static std::string_view trim(std::string_view s)
    {
        const size_t a = s.find_first_not_of(" \t");
        return a == s.npos ? std::string_view{} : s.substr(a, s.find_last_not_of(" \t") - a + 1);
    }
    static bool same(std::string_view a, std::string_view b)
    {
        return a.size() == b.size() && strncasecmp(a.data(), b.data(), a.size()) == 0;
    }
    static std::string value_of(std::string_view line)
    {
        std::string_view v = trim(line.substr(line.find('=') + 1));
        if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front()) v = v.substr(1, v.size() - 2);
        return std::string(v);
    }
    // The key's line, or else the line where its section ends.
    Where locate(std::string_view section, std::string_view key) const
    {
        bool in = false, seen = false;
        size_t end = lines_.size();
        for (size_t i = 0; i < lines_.size(); ++i) {
            const std::string_view line = trim(lines_[i]);
            if (line.empty() || line.front() == ';') continue;
            if (line.front() == '[') {
                if (in) break;
                in = same(trim(line.substr(1, line.find(']') - 1)), section);
                if (in) { seen = true; end = i + 1; }
                continue;
            }
            if (!in) continue;
            const size_t eq = line.find('=');
            if (eq != line.npos && same(trim(line.substr(0, eq)), key)) return {i, true, true};
            end = i + 1;
        }
        return {end, seen, false};
    }

    std::string path_, value_;
    uint64_t stamp_ = 0;
    std::vector<std::string> lines_;
};

inline void ini_read(const char* section, const char* key, const char* def, char* out, size_t size, const char* path)
{
    const std::string* v = Ini::open(path).find(section, key);
    std::snprintf(out, size, "%s", v ? v->c_str() : def);
}
inline void ini_write(const char* section, const char* key, const char* value, const char* path)
{
    Ini& ini = Ini::open(path);
    ini.set(section, key, value);
    ini.save();
}

namespace detail {
inline std::string g_vise_path;
inline void* g_vise_menu_fn = nullptr;
inline uint64_t g_vise_last_probe_ns = 0;

inline uint64_t monotonic_ns()
{
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}
} // namespace detail

// Finds VISE Menu's extension getter (vise_menu_get_ext_v1) in libvise.so if VISE is loaded.
// PengVIn opens mods with RTLD_LOCAL, so RTLD_DEFAULT cannot see libvise.so; dl_iterate_phdr locates its
// loaded path and dlopen(RTLD_NOLOAD) queries the symbol without keeping an extra reference or requiring VISE.
inline void* menu_getter(bool force = false)
{
    const uint64_t now = detail::monotonic_ns();
    if (detail::g_vise_menu_fn) {
        if (!force && now - detail::g_vise_last_probe_ns < 1000000000ull) return detail::g_vise_menu_fn;
        detail::g_vise_last_probe_ns = now;
        void* lib = !detail::g_vise_path.empty() ? dlopen(detail::g_vise_path.c_str(), RTLD_NOW | RTLD_NOLOAD) : nullptr;
        if (lib) {
            void* sym = dlsym(lib, "vise_menu_get_ext_v1");
            dlclose(lib);
            if (sym) {
                detail::g_vise_menu_fn = sym;
                return sym;
            }
        }
        detail::g_vise_path.clear();
        detail::g_vise_menu_fn = nullptr;
    }
    if (!force && detail::g_vise_last_probe_ns && now - detail::g_vise_last_probe_ns < 1000000000ull) return nullptr;
    detail::g_vise_last_probe_ns = now;
    // PengVIn loads mods from unlinked temp copies (<mod>/.pengvin-mod-XXXXXX), falling back to the
    // real filename only on read-only filesystems. Collect all mod/VISE candidates inside dl_iterate_phdr,
    // then probe each outside the loader lock for vise_menu_get_ext_v1.
    std::vector<std::string> candidates;
    dl_iterate_phdr(
        [](dl_phdr_info* info, size_t, void* user) -> int {
            const std::string_view name = info && info->dlpi_name ? info->dlpi_name : "";
            if (name == "libvise.so" || name.ends_with("/libvise.so") ||
                name.find("/.pengvin-mod-") != std::string_view::npos || name.starts_with(".pengvin-mod-")) {
                static_cast<std::vector<std::string>*>(user)->emplace_back(name);
            }
            return 0;
        },
        &candidates);
    for (const auto& path : candidates) {
        void* lib = dlopen(path.c_str(), RTLD_NOW | RTLD_NOLOAD);
        if (!lib) continue;
        void* sym = dlsym(lib, "vise_menu_get_ext_v1");
        dlclose(lib);
        if (sym) {
            detail::g_vise_path = path;
            detail::g_vise_menu_fn = sym;
            return sym;
        }
    }
    return nullptr;
}

} // namespace overkill::os
