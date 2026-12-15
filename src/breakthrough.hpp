#pragma once
#include <array>
#include <bit>
#include <cstdint>
#include <cstdlib>

namespace bt {

// Breakthrough on R rows x C cols (R*C <= 64).
// White starts on rows 0, 1 and advances toward row R-1.
// Black starts on rows R-2, R-1 and advances toward row 0.
// Square index: sq(r, c) = r * C + c.
template <int R, int C>
struct BoardSpec {
    static_assert(R >= 4 && C >= 3 && R * C <= 64, "Invalid Breakthrough dimensions");
    static constexpr int ROWS = R;
    static constexpr int COLS = C;
    static constexpr int SQUARES = R * C;

    static constexpr uint64_t ALL_MASK = (SQUARES == 64) ? ~0ULL : ((1ULL << SQUARES) - 1ULL);
    static constexpr uint64_t ROW_MASK = (1ULL << C) - 1ULL;
    static constexpr uint64_t WHITE_GOAL_MASK = ROW_MASK << ((R - 1) * C);
    static constexpr uint64_t WHITE_PENULT_MASK = ROW_MASK << ((R - 2) * C);
    static constexpr uint64_t WHITE_PREPENULT_MASK = ROW_MASK << ((R - 3) * C);
    static constexpr uint64_t BLACK_GOAL_MASK = ROW_MASK;
    static constexpr uint64_t BLACK_PENULT_MASK = ROW_MASK << C;
    static constexpr uint64_t BLACK_PREPENULT_MASK = ROW_MASK << (2 * C);

    static constexpr uint64_t init_white() {
        return ROW_MASK | (ROW_MASK << C);
    }
    static constexpr uint64_t init_black() {
        return (ROW_MASK << ((R - 2) * C)) | (ROW_MASK << ((R - 1) * C));
    }

    static constexpr uint64_t make_col_mask(int col) {
        uint64_t m = 0;
        for (int r = 0; r < R; ++r) m |= (1ULL << (r * C + col));
        return m;
    }

    static constexpr uint64_t NOT_COL_0 = ALL_MASK & ~make_col_mask(0);
    static constexpr uint64_t NOT_COL_LAST = ALL_MASK & ~make_col_mask(C - 1);

    // Precomputed race cones:
    // w_cone_move[sq]: squares where Black can interfere if White moves FIRST from sq.
    //   (br > r && |bc - c| <= br - r - 1)
    // w_cone_wait[sq]: squares where Black can interfere if Black moves FIRST (can capture sq).
    //   (br > r && |bc - c| <= br - r)
    std::array<uint64_t, SQUARES> w_cone_move{};
    std::array<uint64_t, SQUARES> w_cone_wait{};
    std::array<uint64_t, SQUARES> b_cone_move{};
    std::array<uint64_t, SQUARES> b_cone_wait{};
    std::array<uint16_t, (1 << C)> mirror_row{};

    constexpr BoardSpec() {
        for (int r = 0; r < R; ++r) {
            for (int c = 0; c < C; ++c) {
                int sq = r * C + c;
                uint64_t wcm = 0, wcw = 0, bcm = 0, bcw = 0;
                for (int r2 = 0; r2 < R; ++r2) {
                    for (int c2 = 0; c2 < C; ++c2) {
                        int dc = c2 > c ? (c2 - c) : (c - c2);
                        if (r2 > r) {
                            if (dc <= (r2 - r - 1)) wcm |= (1ULL << (r2 * C + c2));
                            if (dc <= (r2 - r))     wcw |= (1ULL << (r2 * C + c2));
                        }
                        if (r2 < r) {
                            if (dc <= (r - r2 - 1)) bcm |= (1ULL << (r2 * C + c2));
                            if (dc <= (r - r2))     bcw |= (1ULL << (r2 * C + c2));
                        }
                    }
                }
                w_cone_move[sq] = wcm;
                w_cone_wait[sq] = wcw;
                b_cone_move[sq] = bcm;
                b_cone_wait[sq] = bcw;
            }
        }
        for (int m = 0; m < (1 << C); ++m) {
            uint16_t rev = 0;
            for (int c = 0; c < C; ++c) {
                if (m & (1 << c)) rev |= (uint16_t)(1U << (C - 1 - c));
            }
            mirror_row[m] = rev;
        }
    }

    inline uint64_t mirror(uint64_t x) const {
        uint64_t res = 0;
        for (int r = 0; r < R; ++r) {
            uint64_t row = (x >> (r * C)) & ROW_MASK;
            res |= (uint64_t)mirror_row[row] << (r * C);
        }
        return res;
    }

    struct Canon {
        uint64_t w;
        uint64_t b;
    };

    inline Canon canonicalize(uint64_t w, uint64_t b) const {
        uint64_t mw = mirror(w);
        if (mw < w) return {mw, mirror(b)};
        if (mw > w) return {w, b};
        uint64_t mb = mirror(b);
        return (mb < b) ? Canon{mw, mb} : Canon{w, b};
    }

    inline int min_white_dist(uint64_t w) const {
        if (!w) return R;
        int highest_sq = 63 - std::countl_zero(w);
        return (R - 1) - (highest_sq / C);
    }

    inline int min_black_dist(uint64_t b) const {
        if (!b) return R;
        int lowest_sq = std::countr_zero(b);
        return lowest_sq / C;
    }

    // 3-ply unstoppable win check for side-to-move:
    // If White is to move, Black has no pawn on row 1, and White has a pawn on row R-3
    // that can legally move to (R-2, c') which is NOT attacked by any Black pawn on row R-1,
    // then White is 100% guaranteed to win in 3 plies!
    // Returns winning move (from, to) via out params if found.
    inline bool has_3ply_win(uint64_t w, uint64_t b, bool w_turn, int* out_from = nullptr, int* out_to = nullptr) const {
        if (w_turn) {
            if (b & BLACK_PENULT_MASK) return false; // Black threatens 1-ply win
            uint64_t wp = w & WHITE_PREPENULT_MASK;
            if (!wp) return false;
            // Black pawns on row R-1 that attack row R-2 diagonally:
            uint64_t b_top = b & WHITE_GOAL_MASK;
            uint64_t attacked = ((b_top & NOT_COL_0) >> (C + 1)) | ((b_top & NOT_COL_LAST) >> (C - 1));
            uint64_t safe_targets = WHITE_PENULT_MASK & ~attacked;
            if (!safe_targets) return false;

            uint64_t occ = w | b;
            uint64_t empty = ALL_MASK & ~occ;
            uint64_t reach_f = (wp << C) & empty & safe_targets;
            if (reach_f) {
                int to = std::countr_zero(reach_f);
                if (out_from) *out_from = to - C;
                if (out_to) *out_to = to;
                return true;
            }
            uint64_t reach_l = ((wp & NOT_COL_0) << (C - 1)) & ~w & safe_targets;
            if (reach_l) {
                int to = std::countr_zero(reach_l);
                if (out_from) *out_from = to - (C - 1);
                if (out_to) *out_to = to;
                return true;
            }
            uint64_t reach_r = ((wp & NOT_COL_LAST) << (C + 1)) & ~w & safe_targets;
            if (reach_r) {
                int to = std::countr_zero(reach_r);
                if (out_from) *out_from = to - (C + 1);
                if (out_to) *out_to = to;
                return true;
            }
            return false;
        } else {
            if (w & WHITE_PENULT_MASK) return false;
            uint64_t bp = b & BLACK_PREPENULT_MASK;
            if (!bp) return false;
            uint64_t w_bot = w & BLACK_GOAL_MASK;
            uint64_t attacked = ((w_bot & NOT_COL_0) << (C - 1)) | ((w_bot & NOT_COL_LAST) << (C + 1));
            uint64_t safe_targets = BLACK_PENULT_MASK & ~attacked;
            if (!safe_targets) return false;

            uint64_t occ = w | b;
            uint64_t empty = ALL_MASK & ~occ;
            uint64_t reach_f = (bp >> C) & empty & safe_targets;
            if (reach_f) {
                int to = std::countr_zero(reach_f);
                if (out_from) *out_from = to + C;
                if (out_to) *out_to = to;
                return true;
            }
            uint64_t reach_l = ((bp & NOT_COL_0) >> (C + 1)) & ~b & safe_targets;
            if (reach_l) {
                int to = std::countr_zero(reach_l);
                if (out_from) *out_from = to + (C + 1);
                if (out_to) *out_to = to;
                return true;
            }
            uint64_t reach_r = ((bp & NOT_COL_LAST) >> (C - 1)) & ~b & safe_targets;
            if (reach_r) {
                int to = std::countr_zero(reach_r);
                if (out_from) *out_from = to + (C - 1);
                if (out_to) *out_to = to;
                return true;
            }
            return false;
        }
    }

    // Sound unstoppable-pawn (race) win check.
    // Returns: +1 if White provably wins, -1 if Black provably wins, 0 if unknown.
    inline int race_winner(uint64_t w, uint64_t b, bool w_turn) const {
        int min_b = min_black_dist(b);
        int min_w = min_white_dist(w);

        const auto& wc = w_turn ? w_cone_move : w_cone_wait;
        uint64_t ww = w;
        while (ww) {
            int sq = 63 - std::countl_zero(ww);
            ww ^= (1ULL << sq);
            int d_w = (R - 1) - (sq / C);
            if (w_turn ? (d_w > min_b) : (d_w >= min_b)) break;
            if ((b & wc[sq]) == 0) return +1;
        }

        const auto& bc = !w_turn ? b_cone_move : b_cone_wait;
        uint64_t bb = b;
        while (bb) {
            int sq = std::countr_zero(bb);
            bb ^= (1ULL << sq);
            int d_b = sq / C;
            if (!w_turn ? (d_b > min_w) : (d_b >= min_w)) break;
            if ((w & bc[sq]) == 0) return -1;
        }

        return 0;
    }

    struct Move {
        uint8_t from;
        uint8_t to;
        uint8_t is_cap;
    };

    inline int gen_moves(uint64_t w, uint64_t b, bool w_turn, Move* out) const {
        int n = 0;
        uint64_t occ = w | b;

        if (w_turn) {
            uint64_t b_threat = b & BLACK_PENULT_MASK;
            if (b_threat) {
                if (std::popcount(b_threat) >= 2) return 0;
                int tsq = std::countr_zero(b_threat);
                int tc = tsq % C;
                if (tc > 0 && (w & (1ULL << (tc - 1)))) {
                    out[n++] = {(uint8_t)(tc - 1), (uint8_t)tsq, 1};
                }
                if (tc + 1 < C && (w & (1ULL << (tc + 1)))) {
                    out[n++] = {(uint8_t)(tc + 1), (uint8_t)tsq, 1};
                }
                return n;
            }

            uint64_t cap_l = ((w & NOT_COL_0) << (C - 1)) & b;
            uint64_t cap_r = ((w & NOT_COL_LAST) << (C + 1)) & b;
            uint64_t all_caps = cap_l | cap_r;
            while (all_caps) {
                int to = 63 - std::countl_zero(all_caps);
                uint64_t tbit = 1ULL << to;
                all_caps ^= tbit;
                if (cap_l & tbit) out[n++] = {(uint8_t)(to - (C - 1)), (uint8_t)to, 1};
                if (cap_r & tbit) out[n++] = {(uint8_t)(to - (C + 1)), (uint8_t)to, 1};
            }

            uint64_t empty = ALL_MASK & ~occ;
            uint64_t q_fwd = (w << C) & empty;
            uint64_t q_l = ((w & NOT_COL_0) << (C - 1)) & empty;
            uint64_t q_r = ((w & NOT_COL_LAST) << (C + 1)) & empty;
            uint64_t all_q = q_fwd | q_l | q_r;
            while (all_q) {
                int to = 63 - std::countl_zero(all_q);
                uint64_t tbit = 1ULL << to;
                all_q ^= tbit;
                if (q_fwd & tbit) out[n++] = {(uint8_t)(to - C), (uint8_t)to, 0};
                if (q_l & tbit)   out[n++] = {(uint8_t)(to - (C - 1)), (uint8_t)to, 0};
                if (q_r & tbit)   out[n++] = {(uint8_t)(to - (C + 1)), (uint8_t)to, 0};
            }
        } else {
            uint64_t w_threat = w & WHITE_PENULT_MASK;
            if (w_threat) {
                if (std::popcount(w_threat) >= 2) return 0;
                int tsq = std::countr_zero(w_threat);
                int tc = tsq % C;
                int base = (R - 1) * C;
                if (tc > 0 && (b & (1ULL << (base + tc - 1)))) {
                    out[n++] = {(uint8_t)(base + tc - 1), (uint8_t)tsq, 1};
                }
                if (tc + 1 < C && (b & (1ULL << (base + tc + 1)))) {
                    out[n++] = {(uint8_t)(base + tc + 1), (uint8_t)tsq, 1};
                }
                return n;
            }

            uint64_t cap_l = ((b & NOT_COL_0) >> (C + 1)) & w;
            uint64_t cap_r = ((b & NOT_COL_LAST) >> (C - 1)) & w;
            uint64_t all_caps = cap_l | cap_r;
            while (all_caps) {
                int to = std::countr_zero(all_caps);
                uint64_t tbit = 1ULL << to;
                all_caps ^= tbit;
                if (cap_l & tbit) out[n++] = {(uint8_t)(to + (C + 1)), (uint8_t)to, 1};
                if (cap_r & tbit) out[n++] = {(uint8_t)(to + (C - 1)), (uint8_t)to, 1};
            }

            uint64_t empty = ALL_MASK & ~occ;
            uint64_t q_fwd = (b >> C) & empty;
            uint64_t q_l = ((b & NOT_COL_0) >> (C + 1)) & empty;
            uint64_t q_r = ((b & NOT_COL_LAST) >> (C - 1)) & empty;
            uint64_t all_q = q_fwd | q_l | q_r;
            while (all_q) {
                int to = std::countr_zero(all_q);
                uint64_t tbit = 1ULL << to;
                all_q ^= tbit;
                if (q_fwd & tbit) out[n++] = {(uint8_t)(to + C), (uint8_t)to, 0};
                if (q_l & tbit)   out[n++] = {(uint8_t)(to + (C + 1)), (uint8_t)to, 0};
                if (q_r & tbit)   out[n++] = {(uint8_t)(to + (C - 1)), (uint8_t)to, 0};
            }
        }
        return n;
    }
};

inline uint64_t hash_pos(uint64_t w, uint64_t b, bool w_turn) {
    uint64_t h = (w * 0x9E3779B97F4A7C15ULL) ^ (b * 0xBF58476D1CE4E5B9ULL) ^ (w_turn ? 0x94D049BB133111EBULL : 0ULL);
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ULL;
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBULL;
    return h ^ (h >> 31);
}

} // namespace bt
