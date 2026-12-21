#pragma once

/* Thin C++20 wrapper over vise.h. Types that cross the DLL boundary
 * are still the C ones; this header just makes them less awkward to call. */

#include "vise.h"

#include <bit>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace vise {

struct NativeHandle {
    uint64_t lo = 0;
    uint64_t hi = 0;

    bool valid() const noexcept { return lo != 0 || hi != 0; }
};

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct NativeCall {
    vise_native_ctx_v1 ctx{sizeof(vise_native_ctx_v1), 0u, 0u, 0u, {}, {}};

    void reset() noexcept
    {
        ctx = vise_native_ctx_v1{sizeof(vise_native_ctx_v1), 0u, 0u, 0u, {}, {}};
    }

    bool push_u64(uint64_t value) noexcept
    {
        if (ctx.arg_count >= VISE_NATIVE_MAX_ARGS)
            return false;
        ctx.args[ctx.arg_count++] = value;
        return true;
    }

    bool push_i64(int64_t value) noexcept { return push_u64(static_cast<uint64_t>(value)); }

    bool push_u32(uint32_t value) noexcept { return push_u64(static_cast<uint64_t>(value)); }

    bool push_i32(int32_t value) noexcept
    {
        return push_u64(static_cast<uint64_t>(static_cast<uint32_t>(value)));
    }

    bool push_bool(bool value) noexcept { return push_u64(value ? 1u : 0u); }

    bool push_f32(float value) noexcept
    {
        return push_u64(static_cast<uint64_t>(std::bit_cast<uint32_t>(value)));
    }

    bool push_handle(NativeHandle handle) noexcept
    {
        if (ctx.arg_count + 2u > VISE_NATIVE_MAX_ARGS)
            return false;
        ctx.args[ctx.arg_count++] = handle.lo;
        ctx.args[ctx.arg_count++] = handle.hi;
        return true;
    }

    bool push_vec3(Vec3 v) noexcept
    {
        if (ctx.arg_count + 2u > VISE_NATIVE_MAX_ARGS)
            return false;
        uint64_t lo = 0u;
        uint64_t hi = 0u;
        const uint32_t bx = std::bit_cast<uint32_t>(v.x);
        const uint32_t by = std::bit_cast<uint32_t>(v.y);
        const uint32_t bz = std::bit_cast<uint32_t>(v.z);
        lo = static_cast<uint64_t>(bx) | (static_cast<uint64_t>(by) << 32u);
        hi = static_cast<uint64_t>(bz);
        ctx.args[ctx.arg_count++] = lo;
        ctx.args[ctx.arg_count++] = hi;
        return true;
    }

    uint64_t return_u64(uint32_t index = 0u) const noexcept
    {
        return (index < ctx.return_count && index < VISE_NATIVE_MAX_RETURNS) ? ctx.returns[index]
                                                                              : 0u;
    }

    int32_t return_i32(uint32_t index = 0u) const noexcept
    {
        return static_cast<int32_t>(static_cast<uint32_t>(return_u64(index)));
    }

    bool return_bool(uint32_t index = 0u) const noexcept
    {
        return static_cast<uint32_t>(return_u64(index)) != 0u;
    }

    float return_f32(uint32_t index = 0u) const noexcept
    {
        return std::bit_cast<float>(static_cast<uint32_t>(return_u64(index)));
    }

    NativeHandle return_handle(uint32_t index = 0u) const noexcept
    {
        if (index + 1u >= ctx.return_count || index + 1u >= VISE_NATIVE_MAX_RETURNS)
            return {};
        return {ctx.returns[index], ctx.returns[index + 1u]};
    }

    Vec3 return_vec3(uint32_t index = 0u) const noexcept
    {
        if (index + 1u >= ctx.return_count || index + 1u >= VISE_NATIVE_MAX_RETURNS)
            return {};
        const uint64_t lo = ctx.returns[index];
        const uint64_t hi = ctx.returns[index + 1u];
        return {
            std::bit_cast<float>(static_cast<uint32_t>(lo & 0xFFFFFFFFu)),
            std::bit_cast<float>(static_cast<uint32_t>(lo >> 32u)),
            std::bit_cast<float>(static_cast<uint32_t>(hi & 0xFFFFFFFFu)),
        };
    }
};

inline vise_str_view_t view(std::string_view s) noexcept
{
    return {s.data(), s.size()};
}

inline std::string_view view(vise_str_view_t s) noexcept
{
    return {s.data, s.len};
}

inline vise_status_t fill_info(vise_plugin_info_v1 *info,
                               std::string_view name,
                               std::string_view version,
                               std::string_view author) noexcept
{
    if (!info)
        return VISE_ERR_INVALID_ARG;

    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = VISE_ABI_MINOR;
    info->name = view(name);
    info->version = view(version);
    info->author = view(author);
    return VISE_OK;
}

class Host {
public:
    explicit Host(const vise_host_api_v1 *api) noexcept : api_(api) {}

    explicit operator bool() const noexcept { return api_ != nullptr; }

    const vise_host_api_v1 *get() const noexcept { return api_; }

    /* Major must match, host minor must be >= this header, size must cover
     * the vtable this plugin was compiled against. */
    vise_status_t check() const noexcept
    {
        if (!api_)
            return VISE_ERR_INVALID_ARG;
        return vise_host_compatible(api_) ? VISE_OK : VISE_ERR_ABI_MISMATCH;
    }

    void log(vise_log_level_t level, std::string_view message) const noexcept
    {
        if (!api_ || !api_->log)
            return;
        api_->log(api_->ctx, level, view(message));
    }

    vise_status_t register_tick(vise_tick_fn fn, void *user,
                                vise_handle_t *out_handle) const noexcept
    {
        if (!api_ || !api_->register_tick)
            return VISE_ERR_NOT_SUPPORTED;
        return api_->register_tick(api_->ctx, fn, user, out_handle);
    }

    vise_status_t unregister_tick(vise_handle_t handle) const noexcept
    {
        if (!api_ || !api_->unregister_tick)
            return VISE_ERR_NOT_SUPPORTED;
        return api_->unregister_tick(api_->ctx, handle);
    }

    vise_status_t query_capability(std::string_view name, int32_t *out_present) const noexcept
    {
        if (!api_ || !api_->query_capability)
            return VISE_ERR_NOT_SUPPORTED;
        return api_->query_capability(api_->ctx, view(name), out_present);
    }

    bool has_capability(std::string_view name) const noexcept
    {
        int32_t present = 0;
        return query_capability(name, &present) == VISE_OK && present != 0;
    }

    vise_status_t register_ui(std::string_view tab_name, vise_ui_fn fn, void *user,
                              vise_handle_t *out_handle) const noexcept
    {
        if (!api_ || !api_->register_ui)
            return VISE_ERR_NOT_SUPPORTED;
        return api_->register_ui(api_->ctx, view(tab_name), fn, user, out_handle);
    }

    vise_status_t unregister_ui(vise_handle_t handle) const noexcept
    {
        if (!api_ || !api_->unregister_ui)
            return VISE_ERR_NOT_SUPPORTED;
        return api_->unregister_ui(api_->ctx, handle);
    }

    bool has_natives() const noexcept { return has_capability("natives"); }

    vise_status_t invoke_native(uint64_t native_hash, vise_native_ctx_v1 *call_ctx) const noexcept
    {
        if (!api_ || !api_->invoke_native)
            return VISE_ERR_NOT_SUPPORTED;
        return api_->invoke_native(api_->ctx, native_hash, call_ctx);
    }

    vise_status_t invoke_native(uint64_t native_hash, NativeCall &call) const noexcept
    {
        return invoke_native(native_hash, &call.ctx);
    }

    vise_status_t invoke_interface(uint32_t type_id, uint32_t method_slot,
                                   vise_native_ctx_v1 *call_ctx) const noexcept
    {
        if (!api_ || !api_->invoke_interface)
            return VISE_ERR_NOT_SUPPORTED;
        return api_->invoke_interface(api_->ctx, type_id, method_slot, call_ctx);
    }

    vise_status_t invoke_interface(uint32_t type_id, uint32_t method_slot,
                                   NativeCall &call) const noexcept
    {
        return invoke_interface(type_id, method_slot, &call.ctx);
    }

    vise_status_t resolve_native_name(std::string_view name, uint64_t *out_hash) const noexcept
    {
        if (!api_ || !api_->resolve_native_name)
            return VISE_ERR_NOT_SUPPORTED;
        return api_->resolve_native_name(api_->ctx, view(name), out_hash);
    }

private:
    const vise_host_api_v1 *api_;
};

} /* namespace vise */
