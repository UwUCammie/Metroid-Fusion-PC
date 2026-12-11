// mf_sax_ai.h - Pure-logic tactical & sector navigation AI for Roaming SA-X.
//
// Used exclusively by mf_sax.cpp when Roaming SA-X mode is enabled. Kept free
// of guest-bus dependencies so every navigation, vision, and pathfinding rule
// is directly unit-tested by mf_sax_tests.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace mf_sax_ai {

constexpr uint8_t kClipAir = 0;
constexpr uint8_t kClipSolid = 1;
constexpr uint8_t kClipLastSlope = 7;
constexpr uint8_t kClipEnemyOnly = 8;
constexpr uint8_t kClipStopEnemy = 9;
constexpr uint8_t kClipTank = 10;
constexpr uint8_t kClipDoor = 11;
constexpr uint8_t kClipPlatform = 12;

constexpr uint8_t kDiagNone = 0;
constexpr uint8_t kDiagUp = 1;
constexpr uint8_t kDiagDown = 2;

constexpr int kSubPixelsPerBlock = 64;

struct MapRect {
    int x = 0, y = 0, w = 0, h = 0;
    bool contains(int px, int py) const {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
};

// --- Sector-map BFS pathfinding & predictive interception --------------------
// Finds the next minimap step for the wandering hunter across a 32x32 sector
// map, navigating around dead ends and U-bends instead of getting stuck in
// greedy Manhattan local minima. When Samus has a non-zero travel heading
// (samus_dx, samus_dy), prefers intercepting 1-2 screens ahead of her.
template <typename IsRoomTile, typename CanStep>
bool choose_sector_step_ex(int cur_x, int cur_y, int prev_x, int prev_y,
                           int samus_x, int samus_y, int samus_dx, int samus_dy,
                           const MapRect& samus_room, int bias_pct, uint32_t rng,
                           IsRoomTile&& is_room, CanStep&& can_step,
                           int* out_x, int* out_y) {
    constexpr int kDim = 32;
    constexpr int kDirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    if (cur_x < 0 || cur_x >= kDim || cur_y < 0 || cur_y >= kDim) return false;

    auto walkable = [&](int x, int y) {
        return x >= 0 && x < kDim && y >= 0 && y < kDim &&
               is_room(x, y) && !samus_room.contains(x, y);
    };

    int opts[4], opt_n = 0;
    int fwd_opts[4], fwd_n = 0;
    const int tie = static_cast<int>(rng & 3u);
    for (int i = 0; i < 4; ++i) {
        const int d = (i + tie) & 3;
        const int nx = cur_x + kDirs[d][0];
        const int ny = cur_y + kDirs[d][1];
        if (!walkable(nx, ny) || !can_step(cur_x, cur_y, nx, ny)) continue;
        opts[opt_n++] = d;
        if (nx != prev_x || ny != prev_y) fwd_opts[fwd_n++] = d;
    }
    if (opt_n == 0) return false;

    std::array<int16_t, kDim * kDim> dist{};
    dist.fill(-1);
    std::array<uint16_t, kDim * kDim> queue{};
    int qh = 0, qt = 0;

    auto seed_goal = [&](int gx, int gy) {
        if (!walkable(gx, gy)) return false;
        const int idx = gy * kDim + gx;
        if (dist[idx] >= 0) return true;
        dist[idx] = 0;
        queue[qt++] = static_cast<uint16_t>(idx);
        return true;
    };

    bool seeded = false;
    if (samus_dx != 0 || samus_dy != 0) {
        for (int step = 1; step <= 4; ++step) {
            const int ix = samus_x + samus_dx * step;
            const int iy = samus_y + samus_dy * step;
            if (samus_room.contains(ix, iy)) continue;
            if (seed_goal(ix, iy)) {
                seeded = true;
                seed_goal(ix + samus_dx, iy + samus_dy);
            }
            break;
        }
    }

    if (!seeded) {
        int best_border_d = 1 << 20;
        for (int y = 0; y < kDim; ++y) {
            for (int x = 0; x < kDim; ++x) {
                if (!walkable(x, y)) continue;
                bool touches_room = false;
                for (int d = 0; d < 4; ++d) {
                    if (samus_room.contains(x + kDirs[d][0], y + kDirs[d][1])) {
                        touches_room = true;
                        break;
                    }
                }
                if (!touches_room) continue;
                const int md = std::abs(x - samus_x) + std::abs(y - samus_y);
                if (md < best_border_d) best_border_d = md;
            }
        }
        for (int y = 0; y < kDim; ++y) {
            for (int x = 0; x < kDim; ++x) {
                if (!walkable(x, y)) continue;
                bool touches_room = false;
                for (int d = 0; d < 4; ++d) {
                    if (samus_room.contains(x + kDirs[d][0], y + kDirs[d][1])) {
                        touches_room = true;
                        break;
                    }
                }
                if (!touches_room) continue;
                const int md = std::abs(x - samus_x) + std::abs(y - samus_y);
                if (md <= best_border_d + 1) {
                    seed_goal(x, y);
                    seeded = true;
                }
            }
        }
    }

    while (qh < qt) {
        const int idx = queue[qh++];
        const int x = idx % kDim, y = idx / kDim;
        const int16_t next_d = static_cast<int16_t>(dist[idx] + 1);
        for (int d = 0; d < 4; ++d) {
            const int nx = x + kDirs[d][0], ny = y + kDirs[d][1];
            if (!walkable(nx, ny) || !can_step(x, y, nx, ny)) continue;
            const int nidx = ny * kDim + nx;
            if (dist[nidx] >= 0) continue;
            dist[nidx] = next_d;
            queue[qt++] = static_cast<uint16_t>(nidx);
        }
    }

    int best_dir = opts[0];
    int best_score = 1 << 20;
    const int cur_dist = dist[cur_y * kDim + cur_x];
    for (int i = 0; i < opt_n; ++i) {
        const int d = opts[i];
        const int nx = cur_x + kDirs[d][0], ny = cur_y + kDirs[d][1];
        const int nd = dist[ny * kDim + nx];
        int score = (nd >= 0)
            ? (nd * 16 + std::abs(nx - samus_x) + std::abs(ny - samus_y))
            : (10000 + (std::abs(nx - samus_x) + std::abs(ny - samus_y)) * 16);
        if (nx == prev_x && ny == prev_y && opt_n > 1) score += 4;
        if (score < best_score) {
            best_score = score;
            best_dir = d;
        }
    }

    const bool use_best = (static_cast<int>((rng >> 8) % 100u) < bias_pct);
    if (use_best && cur_dist == 0 && seeded) {
        *out_x = cur_x;
        *out_y = cur_y;
        return true;
    }

    int chosen = best_dir;
    if (!use_best) {
        if (fwd_n > 0) {
            chosen = fwd_opts[(rng >> 16) % static_cast<uint32_t>(fwd_n)];
        } else {
            chosen = opts[(rng >> 16) % static_cast<uint32_t>(opt_n)];
        }
    }
    *out_x = cur_x + kDirs[chosen][0];
    *out_y = cur_y + kDirs[chosen][1];
    return true;
}

template <typename IsRoomTile>
bool choose_sector_step(int cur_x, int cur_y, int prev_x, int prev_y,
                        int samus_x, int samus_y, int samus_dx, int samus_dy,
                        const MapRect& samus_room, int bias_pct, uint32_t rng,
                        IsRoomTile&& is_room, int* out_x, int* out_y) {
    return choose_sector_step_ex(cur_x, cur_y, prev_x, prev_y, samus_x, samus_y,
                                 samus_dx, samus_dy, samus_room, bias_pct, rng,
                                 is_room, [](int, int, int, int) { return true; },
                                 out_x, out_y);
}

// --- True 2D Line-of-Sight & Tactical Aiming ---------------------------------
struct VisionResult {
    bool visible = false;    // unobstructed visual LOS (or close proximity)
    bool can_shoot = false;  // clear firing lane along chosen beam angle
    uint8_t aim = kDiagNone;
    bool samus_on_right = false;
    bool samus_below = false;
    bool far_x = false;      // |dx| > 10 blocks
};

template <typename IsSolidBlock>
bool ray_clear(int x0, int y0, int x1, int y1, IsSolidBlock&& is_solid) {
    const int dx = x1 - x0;
    const int dy = y1 - y0;
    const int steps = std::max(std::abs(dx), std::abs(dy)) / 16;
    if (steps <= 1) return true;
    for (int i = 1; i < steps; ++i) {
        const int px = x0 + (dx * i) / steps;
        const int py = y0 + (dy * i) / steps;
        const int bx = px / kSubPixelsPerBlock;
        const int by = py / kSubPixelsPerBlock;
        if (is_solid(bx, by)) return false;
    }
    return true;
}

template <typename IsSolidBlock>
VisionResult evaluate_vision(int sax_x, int sax_y, bool facing_right, bool already_alert,
                             int samus_x, int samus_y, bool samus_morphed,
                             IsSolidBlock&& is_solid) {
    VisionResult r{};
    const int dx = samus_x - sax_x;
    const int dy = (samus_y + 4) - sax_y;
    r.samus_on_right = dx > 0;
    r.samus_below = dy > 0;
    const int adx = std::abs(dx);
    const int ady = std::abs(dy);
    r.far_x = adx > kSubPixelsPerBlock * 10;

    const int max_blocks = already_alert ? 14 : 12;
    const int max_dist = max_blocks * kSubPixelsPerBlock;
    if (adx > max_dist || ady > max_dist) return r;

    const int eye_y = sax_y - (kSubPixelsPerBlock + kSubPixelsPerBlock / 2);
    const int target_y = samus_y - (samus_morphed ? (kSubPixelsPerBlock / 2) : kSubPixelsPerBlock);
    const bool in_front = (facing_right && dx >= -16) || (!facing_right && dx <= 16);
    const bool close_proximity = (adx <= kSubPixelsPerBlock * 3 + 32) &&
                                 (ady <= kSubPixelsPerBlock * 3);

    const bool in_cone = already_alert || close_proximity ||
                         (in_front && ady <= adx * 2 + kSubPixelsPerBlock);
    if (!in_cone) return r;

    const bool los = ray_clear(sax_x, eye_y, samus_x, target_y, is_solid);
    if (!los) return r;
    r.visible = true;

    const int tdy = target_y - eye_y;
    const int atdy = std::abs(tdy);
    int muzzle_x = sax_x + (r.samus_on_right ? (kSubPixelsPerBlock + 4) : -(kSubPixelsPerBlock + 4));
    int muzzle_y = sax_y - (kSubPixelsPerBlock + 16);

    if (atdy * 2 <= adx + 32) {
        r.aim = kDiagNone;
        muzzle_y = sax_y - (kSubPixelsPerBlock + 16);
        r.can_shoot = (adx <= kSubPixelsPerBlock * 10) &&
                      (atdy <= kSubPixelsPerBlock + 24);
    } else if (tdy < 0) {
        r.aim = kDiagUp;
        muzzle_y = sax_y - (kSubPixelsPerBlock * 2 + 8);
        r.can_shoot = (adx >= 32 && adx <= kSubPixelsPerBlock * 9) &&
                      (std::abs(atdy - adx) <= kSubPixelsPerBlock * 2 - 16);
    } else {
        r.aim = kDiagDown;
        muzzle_y = sax_y - (kSubPixelsPerBlock - 16);
        r.can_shoot = (adx >= 32 && adx <= kSubPixelsPerBlock * 9) &&
                      (std::abs(atdy - adx) <= kSubPixelsPerBlock * 2 - 16);
    }

    if (r.can_shoot) {
        if (is_solid(muzzle_x / kSubPixelsPerBlock, muzzle_y / kSubPixelsPerBlock) ||
            !ray_clear(muzzle_x, muzzle_y, samus_x, target_y, is_solid)) {
            r.can_shoot = false;
        }
    }
    return r;
}

// --- In-Room 2D Platforming, Jumping & Climbing Brain ------------------------
enum class NavAction : uint8_t {
    kContinue = 0,
    kTurnAround,
    kJump,
    kClimb,     // tall vertical climb (Space-Jump shaft / wall-ladder ascent)
    kDropDown,
    kMorph,
};

struct NavDecision {
    NavAction action = NavAction::kContinue;
    uint8_t jump_arc = 1;  // 1..4 matching sSaXJumpYVelocity_1..4
    int land_bx = -1;      // intended landing block X for mid-air precision
    int land_by = -1;      // intended landing block Y for mid-air / climb target
    bool reachable = false;
    int path_dist = -1;
};

// Choose the exact sSaXJumpYVelocity index (1=1.6b, 2=3.25b, 3=6.75b, 4=0.69b)
// needed to clear `rise_blocks` cleanly. Never under-jump a 2..3 block ledge
// (arc 1 peaks at 1.625b and cannot clear 2 blocks); SaXMidAir safely clamps
// against ceilings.
inline uint8_t select_jump_arc(int rise_blocks, int headroom_blocks) {
    if (rise_blocks <= 0) return headroom_blocks <= 2 ? 4u : 1u;
    if (rise_blocks == 1) return 1u;
    if (rise_blocks == 2) return 2u;
    return 3u;
}

// Compute a true edge-based 2D platforming & climbing BFS from target over a
// window up to 48x32 blocks. Every turn, jump, climb, drop, and morph decision
// is chosen directly from executable edges out of SA-X's current cell so she
// never oscillates/spins underneath overhanging platforms.
template <typename Grid>
NavDecision plan_room_navigation(const Grid& g, int sax_x, int sax_y,
                                 bool facing_right, int target_x, int target_y,
                                 bool allow_turn = true) {
    NavDecision out{};
    const int sax_bx = std::clamp(sax_x / kSubPixelsPerBlock, 0, g.w - 1);
    // Feet sit on top of block `sax_y / 64`, so lower body block is `(sax_y - 1) / 64`.
    const int sax_by = std::clamp((sax_y - 1) / kSubPixelsPerBlock, 0, g.h - 1);
    const int tgt_bx = std::clamp(target_x / kSubPixelsPerBlock, 0, g.w - 1);
    const int tgt_by = std::clamp((target_y - 1) / kSubPixelsPerBlock, 0, g.h - 1);

    constexpr int kMaxW = 48, kMaxH = 32;
    int ox = 0, oy = 0, ww = 0, wh = 0;
    if (g.w <= kMaxW) {
        ox = 0;
        ww = g.w;
    } else {
        const int span_min = std::clamp(std::min(sax_bx, tgt_bx) - 10, 0, g.w - 1);
        const int span_max = std::clamp(std::max(sax_bx, tgt_bx) + 10, 0, g.w - 1);
        if (span_max - span_min + 1 <= kMaxW) {
            ox = span_min;
            ww = span_max - span_min + 1;
        } else {
            // Long corridor: keep SA-X well inside the 48-block window and bias
            // the remaining reach toward the target so BFS always stays active.
            const int desired_ox = (tgt_bx >= sax_bx) ? (sax_bx - 12) : (sax_bx - (kMaxW - 13));
            ox = std::clamp(desired_ox, 0, g.w - kMaxW);
            ww = kMaxW;
        }
    }
    if (g.h <= kMaxH) {
        oy = 0;
        wh = g.h;
    } else {
        const int span_min = std::clamp(std::min(sax_by, tgt_by) - 10, 0, g.h - 1);
        const int span_max = std::clamp(std::max(sax_by, tgt_by) + 10, 0, g.h - 1);
        if (span_max - span_min + 1 <= kMaxH) {
            oy = span_min;
            wh = span_max - span_min + 1;
        } else {
            // Tall shaft: keep SA-X inside the 32-block window, biased toward target.
            const int desired_oy = (tgt_by >= sax_by) ? (sax_by - 8) : (sax_by - (kMaxH - 9));
            oy = std::clamp(desired_oy, 0, g.h - kMaxH);
            wh = kMaxH;
        }
    }
    if (ww <= 0 || wh <= 0) return out;

    auto in_win = [&](int x, int y) {
        return x >= ox && x < ox + ww && y >= oy && y < oy + wh;
    };
    // Floor slopes (2..7), pass-through platforms (12), enemy-only (8),
    // stop-enemy markers (9), and uncollected tanks (10) are all passable to
    // SA-X horizontally/upward; slopes also support standing directly inside
    // their cell.
    auto is_slope = [&](int x, int y) {
        const uint8_t t = g.at(x, y);
        return t > kClipSolid && t <= kClipLastSlope;
    };
    auto passable = [&](int x, int y) {
        const uint8_t t = g.at(x, y);
        return t == kClipAir || t == kClipPlatform || t == kClipEnemyOnly ||
               t == kClipStopEnemy || t == kClipTank ||
               (t > kClipSolid && t <= kClipLastSlope);
    };
    auto has_support = [&](int x, int y) {
        return is_slope(x, y) || g.floor(x, y + 1);
    };
    auto standable = [&](int x, int y) {
        return passable(x, y) && passable(x, y - 1) && has_support(x, y);
    };
    auto morphable = [&](int x, int y) {
        return passable(x, y) && !passable(x, y - 1) && has_support(x, y);
    };
    auto walkable_cell = [&](int x, int y) {
        return passable(x, y) && has_support(x, y);
    };

    // Check whether SA-X can jump or Space-Jump-climb from standable (fx, fy)
    // to standable (tx, ty) where ty < fy.
    auto can_jump_up = [&](int fx, int fy, int tx, int ty) -> bool {
        const int rise = fy - ty;
        const int adx = std::abs(tx - fx);
        if (rise < 1 || rise > 10 || adx > 3) return false;
        // Straight-up vertical jump (adx == 0) is only valid through a
        // pass-through platform directly above.
        if (adx == 0 && g.at(tx, ty + 1) != kClipPlatform) return false;
        // Launch column must be passable all the way up past landing height.
        for (int cy = fy - 1; cy >= ty - 1; --cy) {
            if (!passable(fx, cy)) return false;
        }
        // Horizontal entry into the landing cell at height ty (and ty - 1) must
        // not pass through a solid wall.
        if (adx > 0) {
            const int step = (tx > fx) ? 1 : -1;
            for (int cx = fx + step; cx != tx; cx += step) {
                if (!passable(cx, ty) || !passable(cx, ty - 1)) return false;
            }
        }
        return true;
    };

    // Snap target into the BFS window and down to nearest floor cell if mid-air.
    int goal_x = std::clamp(tgt_bx, ox, ox + ww - 1);
    int goal_y = std::clamp(tgt_by, oy, oy + wh - 1);
    const bool target_clamped = (goal_x != tgt_bx || goal_y != tgt_by);
    for (int d = 0; d <= 8 && goal_y + d < g.h - 1; ++d) {
        if (walkable_cell(goal_x, goal_y + d)) {
            goal_y += d;
            break;
        }
    }

    static constexpr int kCap = kMaxW * kMaxH;
    std::array<int16_t, kCap> dist{};
    dist.fill(-1);
    std::array<uint8_t, kCap> in_queue{};
    std::array<uint16_t, kCap> queue{};
    int qh = 0, qt = 0, qcount = 0;

    auto push = [&](int x, int y, int16_t d) {
        if (!in_win(x, y)) return;
        const int idx = (y - oy) * ww + (x - ox);
        if (dist[idx] >= 0 && dist[idx] <= d) return;
        dist[idx] = d;
        if (!in_queue[idx]) {
            in_queue[idx] = 1;
            queue[qt] = static_cast<uint16_t>(idx);
            if (++qt == kCap) qt = 0;
            ++qcount;
        }
    };

    if (in_win(goal_x, goal_y) && passable(goal_x, goal_y)) {
        push(goal_x, goal_y, 0);
    } else if (target_clamped) {
        // If the clamped boundary point landed inside a wall, seed the nearest
        // walkable cell along that window edge toward the true target.
        int best_x = -1, best_y = -1, best_md = 1 << 20;
        for (int y = oy; y < oy + wh; ++y) {
            for (int x = ox; x < ox + ww; ++x) {
                if (x != ox && x != ox + ww - 1 && y != oy && y != oy + wh - 1) continue;
                if (!walkable_cell(x, y)) continue;
                const int md = std::abs(x - tgt_bx) + std::abs(y - tgt_by);
                if (md < best_md) {
                    best_md = md;
                    best_x = x;
                    best_y = y;
                }
            }
        }
        if (best_x >= 0) push(best_x, best_y, 0);
    }

    while (qcount > 0) {
        const int idx = queue[qh];
        if (++qh == kCap) qh = 0;
        --qcount;
        in_queue[idx] = 0;
        const int x = ox + (idx % ww);
        const int y = oy + (idx / ww);
        const int16_t cur_d = dist[idx];
        const int16_t nd = static_cast<int16_t>(cur_d + 1);

        // 1) Horizontal step on same floor or 1-block slope step up/down.
        for (int sdx : {-1, 1}) {
            const int nx = x + sdx;
            if (!in_win(nx, y)) continue;
            for (int sdy : {0, -1, 1}) {
                const int ny = y + sdy;
                if (!in_win(nx, ny) || !walkable_cell(nx, ny)) continue;
                if (sdy != 0 && !passable(nx, y) && !passable(x, ny)) continue;
                push(nx, ny, nd);
            }
        }

        // 2) Reverse of jumping UP or Space-Jump climbing UP (1..10 blocks,
        //    including straight up through pass-through platforms).
        if (standable(x, y)) {
            for (int rise = 1; rise <= 10; ++rise) {
                const int ny = y + rise;
                if (!in_win(x, ny)) break;
                const int16_t edge_cost = static_cast<int16_t>(rise <= 6 ? 2 : 3);
                for (int sdx : {-3, -2, -1, 0, 1, 2, 3}) {
                    const int nx = x + sdx;
                    if (!in_win(nx, ny) || !standable(nx, ny)) continue;
                    if (can_jump_up(nx, ny, x, y)) {
                        push(nx, ny, static_cast<int16_t>(cur_d + edge_cost));
                    }
                }
            }
        }

        // 3) Reverse of dropping DOWN off a ledge into an open shaft.
        if (walkable_cell(x, y)) {
            bool shaft_clear = true;
            for (int drop = 1; drop <= 10 && shaft_clear; ++drop) {
                const int ny = y - drop;
                if (ny < oy || !passable(x, ny)) { shaft_clear = false; break; }
                // Must not have a solid/platform floor blocking the drop shaft.
                if (drop > 1 && g.floor(x, ny + 1)) { shaft_clear = false; break; }
                for (int sdx : {-1, 1}) {
                    const int nx = x + sdx;
                    if (in_win(nx, ny) && standable(nx, ny) && !g.floor(x, ny + 1)) {
                        push(nx, ny, static_cast<int16_t>(cur_d + 2));
                    }
                }
            }
        }

        // 4) Reverse of jumping ACROSS a real 1..3 block pit at the same height.
        if (standable(x, y)) {
            for (int gap = 2; gap <= 4; ++gap) {
                for (int sdx : {-1, 1}) {
                    const int nx = x + sdx * gap;
                    if (!in_win(nx, y) || !standable(nx, y)) continue;
                    bool gap_air = true;
                    bool has_pit = false;
                    for (int k = 1; k < gap; ++k) {
                        const int cx = x + sdx * k;
                        if (!passable(cx, y) || !passable(cx, y - 1)) {
                            gap_air = false;
                            break;
                        }
                        if (!g.floor(cx, y + 1)) has_pit = true;
                    }
                    if (gap_air && has_pit) push(nx, y, static_cast<int16_t>(cur_d + 2));
                }
            }
        }
    }

    auto dist_at = [&](int x, int y) -> int {
        if (!in_win(x, y)) return -1;
        return dist[(y - oy) * ww + (x - ox)];
    };

    const int cur_d = dist_at(sax_bx, sax_by);
    out.reachable = cur_d >= 0;
    out.path_dist = cur_d;

    const int dir = facing_right ? 1 : -1;
    const int sub_x = sax_x & 63;

    // Measure passable headroom directly above SA-X (pass-through platforms do
    // not block upward jumps!).
    int headroom = 0;
    for (int h = 1; h <= 10; ++h) {
        if (passable(sax_bx, sax_by - h)) ++headroom;
        else break;
    }

    // Evaluate ONLY actual executable edges from (sax_bx, sax_by) when facing `d`.
    struct Candidate {
        int score = 1 << 20;  // lower BFS distance is better
        int tie = 1 << 20;    // secondary tie-break (prefer simpler/shorter moves)
        NavDecision dec{};
    };
    auto eval_dir = [&](int d) -> Candidate {
        Candidate best{};
        auto consider = [&](int sc, int tie, NavAction act, uint8_t arc, int lx, int ly) {
            if (sc < 0) return;
            if (sc < best.score || (sc == best.score && tie < best.tie)) {
                best.score = sc;
                best.tie = tie;
                best.dec.action = act;
                best.dec.jump_arc = arc;
                best.dec.land_bx = lx;
                best.dec.land_by = ly;
            }
        };

        const int a1 = sax_bx + d;
        const int a2 = sax_bx + d * 2;
        const bool is_fwd = (d == dir);
        const bool near_edge = is_fwd ? (facing_right ? (sub_x >= 18) : (sub_x <= 46)) : true;

        // A) Walk / run / slope step forward (or Morph Ball into 1-block tunnel).
        for (int sdy : {0, -1, 1}) {
            const int ny = sax_by + sdy;
            if (!in_win(a1, ny) || !walkable_cell(a1, ny)) continue;
            if (sdy != 0 && !passable(a1, sax_by) && !passable(sax_bx, ny)) continue;
            const int dd = dist_at(a1, ny);
            if (dd < 0) continue;
            if (sdy == 0 && morphable(a1, ny)) {
                // Morph only when close to the tunnel entrance (or scoring back side).
                consider(dd, 10, near_edge ? NavAction::kMorph : NavAction::kContinue, 1, a1, ny);
            } else if (standable(a1, ny)) {
                consider(dd, 5 + std::abs(sdy), NavAction::kContinue, 1, a1, ny);
            }
        }
        // Also check 2 blocks ahead if morph tunnel entrance is 1 block away.
        if (morphable(a1, sax_by)) {
            const int md2 = dist_at(a2, sax_by);
            if (md2 >= 0) {
                consider(md2, 12, near_edge ? NavAction::kMorph : NavAction::kContinue, 1, a1, sax_by);
            }
        }

        // B) Jump UP or Space-Jump-climb UP from (sax_bx, sax_by) in direction `d`
        //    (including straight-up jump through a pass-through platform, dx == 0).
        if (headroom >= 2) {
            const int max_rise = std::min(10, headroom);
            for (int dx = 0; dx <= 3; ++dx) {
                const int lx = sax_bx + d * dx;
                for (int rise = 1; rise <= max_rise; ++rise) {
                    const int ly = sax_by - rise;
                    if (!in_win(lx, ly) || !standable(lx, ly)) continue;
                    const int ld = dist_at(lx, ly);
                    if (ld < 0) continue;
                    if (!can_jump_up(sax_bx, sax_by, lx, ly)) continue;
                    const NavAction act = (rise <= 6) ? NavAction::kJump : NavAction::kClimb;
                    const uint8_t arc = select_jump_arc(rise, headroom);
                    // Prefer launching from 1-2 blocks out over 3 blocks out, and
                    // prefer lower rise when BFS distance ties.
                    const int tie = 20 + rise * 2 + dx * 3;
                    consider(ld, tie, act, arc, lx, ly);
                }
            }
        }

        // C) Drop DOWN off a ledge at a1.
        if (passable(a1, sax_by) && !g.floor(a1, sax_by + 1)) {
            for (int drop = 1; drop <= 10; ++drop) {
                const int ly = sax_by + drop;
                if (!passable(a1, ly)) break;
                if (g.floor(a1, ly + 1)) {
                    const int dd = dist_at(a1, ly);
                    if (dd >= 0) {
                        consider(dd, 15 + drop,
                                 near_edge ? NavAction::kDropDown : NavAction::kContinue,
                                 1, a1, ly);
                    }
                    break;
                }
            }
            // D) Jump ACROSS a 1..3 block pit at same height.
            for (int gap = 2; gap <= 4; ++gap) {
                const int lx = sax_bx + d * gap;
                if (!in_win(lx, sax_by) || !standable(lx, sax_by)) continue;
                bool gap_ok = true;
                for (int k = 1; k < gap; ++k) {
                    if (!passable(sax_bx + d * k, sax_by) ||
                        !passable(sax_bx + d * k, sax_by - 1)) {
                        gap_ok = false;
                        break;
                    }
                }
                if (!gap_ok) continue;
                const int gd = dist_at(lx, sax_by);
                if (gd >= 0) {
                    consider(gd, 18 + gap,
                             near_edge ? NavAction::kJump : NavAction::kContinue,
                             select_jump_arc(0, headroom), lx, sax_by);
                }
            }
        }

        return best;
    };

    const int ahead1 = sax_bx + dir;
    const int raw_dx = target_x - sax_x;
    const bool target_behind = (facing_right && raw_dx < -80) || (!facing_right && raw_dx > 80);

    // Measure solid wall obstacle directly ahead (1 block away, or 2 blocks away
    // before stock SaXArcCheckCollisionRunning's 1.875-block turnaround fires!).
    auto solid_wall_height = [&](int wx) -> int {
        if (passable(wx, sax_by) && passable(wx, sax_by - 1)) return 0;
        for (int r = 1; r <= 10; ++r) {
            if (passable(wx, sax_by - r) && passable(wx, sax_by - r - 1)) return r;
        }
        return 99;  // impassable ceiling-to-floor wall
    };
    const int wall1_h = solid_wall_height(ahead1);
    const bool wall1_near = wall1_h > 0 && (facing_right ? (sub_x >= 12) : (sub_x <= 52));

    if (out.reachable) {
        const Candidate fwd = eval_dir(dir);
        const Candidate back = eval_dir(-dir);

        // Already on Samus's exact tile (cur_d == 0): only turn if she clearly
        // moved well past us (80 sub-px = 1.25 block deadzone so we never shimmy!).
        if (cur_d == 0) {
            if (allow_turn && target_behind) {
                out.action = NavAction::kTurnAround;
                return out;
            }
            out.action = NavAction::kContinue;
            return out;
        }

        // Strong anti-shimmy commitment:
        // 1) If a forward executable action strictly makes progress, keep
        //    committing to it unless turning around saves at least 3 BFS steps.
        if (fwd.score < cur_d && fwd.score <= back.score + 2) {
            out.action = fwd.dec.action;
            out.jump_arc = fwd.dec.jump_arc;
            out.land_bx = fwd.dec.land_bx;
            out.land_by = fwd.dec.land_by;
            return out;
        }
        // 2) Under a solid ceiling/bridge with target above, crossing the exact
        //    midpoint saddle between two nearly-equal exits raises dist by +1 for
        //    one tile before dropping again. Commit forward if 2 tiles ahead
        //    does not climb away (prevents bridge-midpoint shimmying while still
        //    turning cleanly out of true dead ends).
        if (target_y < sax_y - kSubPixelsPerBlock && headroom <= 2 &&
            fwd.score <= cur_d + 1 && fwd.score <= back.score + 2) {
            const int d2 = dist_at(sax_bx + dir * 2, sax_by);
            if (d2 >= 0 && d2 <= cur_d + 1) {
                out.action = fwd.dec.action;
                out.jump_arc = fwd.dec.jump_arc;
                out.land_bx = fwd.dec.land_bx;
                out.land_by = fwd.dec.land_by;
                return out;
            }
        }

        // Turn around ONLY when an executable move behind us makes progress AND
        // either forward makes no progress or backward is meaningfully shorter.
        if (back.score < cur_d && (fwd.score >= cur_d || back.score + 2 < fwd.score)) {
            if (allow_turn || (wall1_near && passable(sax_bx - dir, sax_by))) {
                out.action = NavAction::kTurnAround;
                return out;
            }
        }

        // If forward still has a valid jump/climb/drop/morph, take it.
        if (fwd.score < (1 << 20)) {
            out.action = fwd.dec.action;
            out.jump_arc = fwd.dec.jump_arc;
            out.land_bx = fwd.dec.land_bx;
            out.land_by = fwd.dec.land_by;
            return out;
        }
    }

    // --- Fallback heuristics (target outside BFS window or sealed off) -------
    if (allow_turn && target_behind) {
        out.action = NavAction::kTurnAround;
        return out;
    }

    const bool near_front_edge = facing_right ? (sub_x >= 18) : (sub_x <= 46);

    // Jump straight up through a pass-through platform if target is above us.
    if (target_y < sax_y - kSubPixelsPerBlock && headroom >= 2 &&
        g.at(sax_bx, sax_by - 1) == kClipPlatform &&
        standable(sax_bx, sax_by - 2)) {
        out.action = NavAction::kJump;
        out.jump_arc = select_jump_arc(2, headroom);
        out.land_bx = sax_bx;
        out.land_by = sax_by - 2;
        return out;
    }

    // Morph into 1-block tunnel directly ahead when target is roughly level.
    if (near_front_edge && morphable(ahead1, sax_by) &&
        std::abs(target_y - sax_y) <= kSubPixelsPerBlock * 2) {
        out.action = NavAction::kMorph;
        out.land_bx = ahead1;
        out.land_by = sax_by;
        return out;
    }

    // Climb / jump over wall directly ahead (or turn around if impassable and
    // cooldown allows with open space behind us — never swivel in 1-block niches).
    if (wall1_near) {
        if (wall1_h >= 1 && wall1_h <= 10 && headroom >= wall1_h) {
            out.action = (wall1_h <= 6) ? NavAction::kJump : NavAction::kClimb;
            out.jump_arc = select_jump_arc(wall1_h, headroom);
            out.land_bx = ahead1;
            out.land_by = sax_by - wall1_h;
            return out;
        }
        if (allow_turn && passable(sax_bx - dir, sax_by)) {
            out.action = NavAction::kTurnAround;
            return out;
        }
    }

    // Pit ahead: drop down if target is lower, otherwise jump across.
    if (near_front_edge && passable(ahead1, sax_by) && !g.floor(ahead1, sax_by + 1)) {
        if (target_y > sax_y + kSubPixelsPerBlock) {
            out.action = NavAction::kDropDown;
            out.land_bx = ahead1;
            out.land_by = sax_by + 2;
            return out;
        }
        out.action = NavAction::kJump;
        out.jump_arc = select_jump_arc(0, headroom);
        out.land_bx = sax_bx + dir * 2;
        out.land_by = sax_by;
        return out;
    }

    out.action = NavAction::kContinue;
    return out;
}

// --- Reachability-Aware Room Spawn Selection ---------------------------------
template <typename Grid>
bool choose_reachable_spawn(const Grid& g, int samus_bx, int samus_by,
                            int min_spawn_blocks, uint32_t rng_seed,
                            int* out_bx, int* out_by) {
    if (g.w < 8 || g.h < 6 || g.w * g.h > 0x3000) return false;
    const int n = g.w * g.h;
    std::array<uint8_t, 0x3000> visited{};
    std::array<uint16_t, 0x3000> queue{};
    int qh = 0, qt = 0;

    auto passable = [&](int x, int y) {
        const uint8_t t = g.at(x, y);
        return t == kClipAir || t == kClipPlatform || t == kClipEnemyOnly;
    };

    const int sx = std::clamp(samus_bx, 1, g.w - 2);
    const int sy = std::clamp(samus_by, 1, g.h - 2);
    auto push = [&](int x, int y) {
        if (x < 1 || x >= g.w - 1 || y < 1 || y >= g.h - 1) return;
        const int idx = y * g.w + x;
        if (visited[idx] || !passable(x, y)) return;
        visited[idx] = 1;
        if (qt < n) queue[qt++] = static_cast<uint16_t>(idx);
    };

    push(sx, sy);
    if (qt == 0) push(sx, sy - 1);
    while (qh < qt) {
        const int idx = queue[qh++];
        const int x = idx % g.w, y = idx / g.w;
        push(x + 1, y);
        push(x - 1, y);
        push(x, y + 1);
        push(x, y - 1);
    }

    uint32_t rng = rng_seed ? rng_seed : 0x9E3779B9u;
    auto next_rng = [&]() {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        return rng;
    };

    int best_score = -1000000;
    int best_x = -1, best_y = -1;
    for (int x = 2; x < g.w - 2; ++x) {
        for (int y = 3; y < g.h - 1; ++y) {
            if (!g.floor(x, y + 1)) continue;
            bool clear = true;
            for (int dx = -1; dx <= 1 && clear; ++dx)
                for (int dy = 0; dy < 3 && clear; ++dy)
                    clear = passable(x + dx, y - dy);
            if (!clear) continue;
            const int dxb = std::abs(x - samus_bx), dyb = std::abs(y - samus_by);
            if (dxb < min_spawn_blocks && dyb < min_spawn_blocks) continue;
            const bool reach = visited[y * g.w + x] != 0;
            int score = (reach ? 500 : 0) + dxb * 4 - dyb * 6 +
                        static_cast<int>(next_rng() % 12u);
            if (g.floor(x - 2, y + 1) && g.floor(x + 2, y + 1)) score += 12;
            if (score > best_score) {
                best_score = score;
                best_x = x;
                best_y = y;
            }
        }
    }
    if (best_x < 0) return false;
    *out_bx = best_x;
    *out_by = best_y;
    return true;
}

}  // namespace mf_sax_ai
