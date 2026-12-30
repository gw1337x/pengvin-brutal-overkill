// Directional limb velocity and blast trilateration (cherry-picked from WinterMeat's Overkill VI 2.0.0, GPL-3.0-only).
// Plain maths, no game calls. The game's cut takes a push and a spin in world directions (its own gunshot code,
// 0x26E0180, fills them from the shot's line, weaker with distance, always with some lift).
#pragma once
#include <algorithm>
#include <cmath>

namespace cut_push {
struct Vec { float x = 0, y = 0, z = 0; };
struct Push { Vec v{}, spin{}; };
constexpr float kStrongest = 9.f;
constexpr float kDrops = 1.f;

inline float length(Vec v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
inline Vec minus(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec unit(Vec v)
{
    const float n = length(v);
    return std::isfinite(n) && n > 1e-3f ? Vec{v.x / n, v.y / n, v.z / n} : Vec{};
}

// `way`: the way the attack was going (any length; none: straight up). `lift`: how much of the speed also goes upwards.
inline Push make(Vec way, float speed, float lift)
{
    const Vec d = unit(way);
    speed = std::isfinite(speed) ? std::clamp(speed, 0.f, kStrongest) : 0.f;
    Push p;
    // never into the ground: from straight above it is not thrown anywhere, it drops
    p.v = {d.x * speed, d.y * speed, (std::max)(d.z, 0.f) * speed + lift * speed + .2f};
    if (const float n = length(p.v); n > kStrongest) {
        const float k = kStrongest / n;
        p.v = {p.v.x * k, p.v.y * k, p.v.z * k};
    }
    // tumbles over in the direction it goes, faster the harder it was hit
    const float turn = (std::min)(3.f, .3f + .4f * speed), flat = std::sqrt(d.x * d.x + d.y * d.y);
    if (flat > .1f) p.spin = {-d.y / flat * turn, d.x / flat * turn, turn * .25f};
    else p.spin = {turn, -turn, turn * .5f};
    return p;
}

inline float flat_speed(const Push& p) { return std::sqrt(p.v.x * p.v.x + p.v.y * p.v.y); }
inline bool drops(const Push& p) { return length(p.v) < kDrops; }

// How fast this kind of attack throws at full force; `force` 0..1 is how hard this hit was.
inline float speed(float full, float force)
{
    force = std::isfinite(force) ? std::clamp(force, 0.f, 1.f) : 0.f;
    return full * (.25f + .75f * force);
}

// A moving car or a fall: the speed (m/s) of what hit.
inline float from_motion(float metres_per_second) { return (std::min)(kStrongest, .35f * metres_per_second); }

// Where a blast went off, from how far it is (`gap_to(point)`, below 0: not found) from four points round `at`.
template <class Far>
inline bool blast_centre(Vec at, Far gap_to, Vec& centre)
{
    constexpr float s = 1.f;
    const float d0 = gap_to(at), dx = gap_to(Vec{at.x + s, at.y, at.z}),
                dy = gap_to(Vec{at.x, at.y + s, at.z}), dz = gap_to(Vec{at.x, at.y, at.z + s});
    if (d0 < 0 || dx < 0 || dy < 0 || dz < 0) return false;
    auto axis = [&](float d) { return (d0 * d0 - d * d + s * s) / (2 * s); };
    const Vec off{axis(dx), axis(dy), axis(dz)};
    if (!std::isfinite(length(off)) || std::fabs(length(off) - d0) > .5f) return false;
    centre = {at.x + off.x, at.y + off.y, at.z + off.z};
    return true;
}
} // namespace cut_push
