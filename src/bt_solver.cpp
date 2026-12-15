#include "breakthrough.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace bt;

static constexpr uint32_t INF = 1000000000U;

struct TTEntry {
    uint64_t w;
    uint64_t b;
    uint32_t phi;
    uint32_t delta;
    uint32_t work;
    uint8_t best_from;
    uint8_t best_to;
    uint8_t flags; // bit 0: valid, bit 1: solved, bit 2: w_turn
    uint8_t pad;
};
static_assert(sizeof(TTEntry) == 32, "TTEntry must be 32 bytes");

struct TTBucket {
    TTEntry e[4];
};

class TranspositionTable {
public:
    explicit TranspositionTable(size_t mb) {
        size_t bytes = mb * 1024ULL * 1024ULL;
        size_t num_buckets = bytes / sizeof(TTBucket);
        size_t p2 = 1;
        while ((p2 << 1) <= num_buckets) p2 <<= 1;
        mask_ = p2 - 1;
        buckets_.resize(p2);
        std::memset(buckets_.data(), 0, p2 * sizeof(TTBucket));
    }

    size_t capacity_entries() const { return (mask_ + 1) * 4; }
    size_t used_entries() const { return used_; }

    bool probe(uint64_t w, uint64_t b, bool w_turn, uint32_t& phi, uint32_t& delta,
               uint8_t* best_from = nullptr, uint8_t* best_to = nullptr) const {
        uint64_t h = hash_pos(w, b, w_turn);
        const TTBucket& bk = buckets_[h & mask_];
        uint8_t turn_bit = w_turn ? 4 : 0;
        for (int i = 0; i < 4; ++i) {
            uint8_t f = bk.e[i].flags;
            if ((f & 5) == (1 | turn_bit) && bk.e[i].w == w && bk.e[i].b == b) {
                phi = bk.e[i].phi;
                delta = bk.e[i].delta;
                if (best_from) *best_from = bk.e[i].best_from;
                if (best_to) *best_to = bk.e[i].best_to;
                return true;
            }
        }
        return false;
    }

    void store(uint64_t w, uint64_t b, bool w_turn, uint32_t phi, uint32_t delta,
               uint32_t work, uint8_t best_from, uint8_t best_to) {
        uint64_t h = hash_pos(w, b, w_turn);
        TTBucket& bk = buckets_[h & mask_];
        uint8_t turn_bit = w_turn ? 4 : 0;
        bool is_solved = (phi == 0 || delta == 0);
        int victim = -1;
        uint32_t min_prio = UINT32_MAX;

        for (int i = 0; i < 4; ++i) {
            uint8_t f = bk.e[i].flags;
            if (!(f & 1)) {
                victim = i;
                ++used_;
                break;
            }
            if ((f & 5) == (1 | turn_bit) && bk.e[i].w == w && bk.e[i].b == b) {
                if (f & 2) {
                    if (is_solved) {
                        bk.e[i].phi = phi;
                        bk.e[i].delta = delta;
                        if (best_from != 255) {
                            bk.e[i].best_from = best_from;
                            bk.e[i].best_to = best_to;
                        }
                    }
                    return;
                }
                bk.e[i].phi = phi;
                bk.e[i].delta = delta;
                if (work > bk.e[i].work) bk.e[i].work = work;
                if (best_from != 255) {
                    bk.e[i].best_from = best_from;
                    bk.e[i].best_to = best_to;
                }
                if (is_solved) bk.e[i].flags |= 2;
                return;
            }
            uint32_t prio = bk.e[i].work + ((f & 2) ? 100000000U : 0U);
            if (prio < min_prio) {
                min_prio = prio;
                victim = i;
            }
        }
        bk.e[victim].w = w;
        bk.e[victim].b = b;
        bk.e[victim].phi = phi;
        bk.e[victim].delta = delta;
        bk.e[victim].work = work;
        bk.e[victim].best_from = best_from;
        bk.e[victim].best_to = best_to;
        bk.e[victim].flags = 1 | turn_bit | (is_solved ? 2 : 0);
    }

private:
    std::vector<TTBucket> buckets_;
    size_t mask_ = 0;
    size_t used_ = 0;
};

template <int R, int C>
class BreakthroughSolver {
public:
    static constexpr BoardSpec<R, C> SPEC{};

    BreakthroughSolver(size_t tt_mb, bool use_race = true)
        : tt_(tt_mb), use_race_(use_race) {}

    struct Result {
        bool white_wins;
        bool solved;
        uint32_t phi;
        uint32_t delta;
        uint64_t nodes;
        uint64_t race_hits;
        double seconds;
    };

    Result solve(uint64_t max_nodes = 0) {
        nodes_ = 0;
        race_hits_ = 0;
        max_nodes_ = max_nodes;
        start_time_ = std::chrono::steady_clock::now();
        last_report_ = start_time_;

        uint64_t w0 = SPEC.init_white();
        uint64_t b0 = SPEC.init_black();
        auto root_res = mid(w0, b0, true, INF, INF, true);

        uint32_t phi = root_res.first, delta = root_res.second;

        auto now = std::chrono::steady_clock::now();
        double secs = std::chrono::duration<double>(now - start_time_).count();
        bool solved = (phi == 0 || delta == 0);
        bool white_wins = (phi == 0);
        return {white_wins, solved, phi, delta, nodes_, race_hits_, secs};
    }

    // Export an explicit, standalone proof DAG to a text file (zero reliance on race patterns!).
    // Every OR node (winner to move) lists its winning move; every AND node (loser to move)
    // is verified by checking all legal replies lead to nodes in the DAG.
    bool export_proof(const std::string& path, bool white_wins) {
        std::ofstream out(path);
        if (!out) return false;
        out << "# Breakthrough Proof DAG\n";
        out << "BOARD " << R << " " << C << "\n";
        out << "WINNER " << (white_wins ? "WHITE" : "BLACK") << "\n";

        uint64_t w0 = SPEC.init_white();
        uint64_t b0 = SPEC.init_black();
        std::unordered_set<uint64_t> visited_hashes;
        // Use exact key set: map (canon_w, canon_b, w_turn) -> bool
        struct Key {
            uint64_t w, b;
            bool wt;
            bool operator==(const Key& o) const { return w == o.w && b == o.b && wt == o.wt; }
        };
        struct KeyHash {
            size_t operator()(const Key& k) const { return hash_pos(k.w, k.b, k.wt); }
        };
        std::unordered_set<Key, KeyHash> visited;
        uint64_t exported = 0;

        auto dump_node = [&](auto& self, uint64_t w, uint64_t b, bool w_turn) -> bool {
            // Terminal check
            if ((w & SPEC.WHITE_GOAL_MASK) || !b) return white_wins;
            if ((b & SPEC.BLACK_GOAL_MASK) || !w) return !white_wins;

            auto cw = SPEC.canonicalize(w, b);
            Key key{cw.w, cw.b, w_turn};
            if (visited.count(key)) return true;

            bool winner_turn = (w_turn == white_wins);

            if (winner_turn) {
                // 1-ply immediate win?
                if (w_turn && (w & SPEC.WHITE_PENULT_MASK)) {
                    int from = std::countr_zero(w & SPEC.WHITE_PENULT_MASK);
                    int fc = from % C;
                    // Pick any legal move to row R-1
                    int to = -1;
                    if (!(b & (1ULL << (from + C))) && !(w & (1ULL << (from + C)))) to = from + C;
                    else if (fc > 0) to = from + C - 1;
                    else to = from + C + 1;
                    visited.insert(key);
                    out << "W " << std::hex << w << " " << b << std::dec << " " << (w_turn ? 1 : 0)
                        << " " << from << " " << to << "\n";
                    ++exported;
                    return true;
                }
                if (!w_turn && (b & SPEC.BLACK_PENULT_MASK)) {
                    int from = std::countr_zero(b & SPEC.BLACK_PENULT_MASK);
                    int fc = from % C;
                    int to = -1;
                    if (!(w & (1ULL << (from - C))) && !(b & (1ULL << (from - C)))) to = from - C;
                    else if (fc > 0) to = from - C - 1;
                    else to = from - C + 1;
                    visited.insert(key);
                    out << "W " << std::hex << w << " " << b << std::dec << " " << (w_turn ? 1 : 0)
                        << " " << from << " " << to << "\n";
                    ++exported;
                    return true;
                }

                // 3-ply immediate win?
                {
                    int f3 = -1, t3 = -1;
                    if (SPEC.has_3ply_win(w, b, w_turn, &f3, &t3)) {
                        visited.insert(key);
                        out << "W " << std::hex << w << " " << b << std::dec << " " << (w_turn ? 1 : 0)
                            << " " << f3 << " " << t3 << "\n";
                        ++exported;
                        uint64_t nw = w_turn ? ((w ^ (1ULL << f3)) | (1ULL << t3)) : (w & ~(1ULL << t3));
                        uint64_t nb = w_turn ? (b & ~(1ULL << t3)) : ((b ^ (1ULL << f3)) | (1ULL << t3));
                        return self(self, nw, nb, !w_turn);
                    }
                }

                // Race win? If winner has an uncontested pawn faster than opponent, march it straight!
                if (use_race_) {
                    int rw = SPEC.race_winner(w, b, w_turn);
                    if ((rw == 1 && white_wins) || (rw == -1 && !white_wins)) {
                        int from = -1, to = -1;
                        if (w_turn) {
                            int min_b = SPEC.min_black_dist(b);
                            uint64_t ww = w;
                            while (ww) {
                                int sq = 63 - std::countl_zero(ww);
                                ww ^= (1ULL << sq);
                                int d_w = (R - 1) - (sq / C);
                                if (d_w <= min_b && (b & SPEC.w_cone_move[sq]) == 0) {
                                    // March frontmost pawn in this column
                                    int col = sq % C;
                                    int top_sq = sq;
                                    for (int rr = R - 2; rr > sq / C; --rr) {
                                        if (w & (1ULL << (rr * C + col))) { top_sq = rr * C + col; break; }
                                    }
                                    from = top_sq;
                                    to = top_sq + C;
                                    break;
                                }
                            }
                        } else {
                            int min_w = SPEC.min_white_dist(w);
                            uint64_t bb = b;
                            while (bb) {
                                int sq = std::countr_zero(bb);
                                bb ^= (1ULL << sq);
                                int d_b = sq / C;
                                if (d_b <= min_w && (w & SPEC.b_cone_move[sq]) == 0) {
                                    int col = sq % C;
                                    int bot_sq = sq;
                                    for (int rr = 1; rr < sq / C; ++rr) {
                                        if (b & (1ULL << (rr * C + col))) { bot_sq = rr * C + col; break; }
                                    }
                                    from = bot_sq;
                                    to = bot_sq - C;
                                    break;
                                }
                            }
                        }
                        if (from >= 0) {
                            visited.insert(key);
                            out << "W " << std::hex << w << " " << b << std::dec << " " << (w_turn ? 1 : 0)
                                << " " << from << " " << to << "\n";
                            ++exported;
                            uint64_t nw = w_turn ? ((w ^ (1ULL << from)) | (1ULL << to)) : (w & ~(1ULL << to));
                            uint64_t nb = w_turn ? (b & ~(1ULL << to)) : ((b ^ (1ULL << from)) | (1ULL << to));
                            return self(self, nw, nb, !w_turn);
                        }
                    }
                }

                // Otherwise find a proven winning move via TT (re-solving on-demand if evicted)
                typename BoardSpec<R, C>::Move moves[48];
                int nm = SPEC.gen_moves(w, b, w_turn, moves);
                int chosen = -1;
                auto find_chosen = [&]() {
                    // Check stored best_move first if available
                    uint32_t sphi = 1, sdelta = 1;
                    uint8_t bf = 255, bt = 255;
                    bool mirrored = (cw.w != w || cw.b != b);
                    if (tt_.probe(cw.w, cw.b, w_turn, sphi, sdelta, &bf, &bt) && bf != 255) {
                        uint8_t of = mirrored ? (uint8_t)((bf / C) * C + (C - 1 - (bf % C))) : bf;
                        uint8_t ot = mirrored ? (uint8_t)((bt / C) * C + (C - 1 - (bt % C))) : bt;
                        for (int i = 0; i < nm; ++i) {
                            if (moves[i].from == of && moves[i].to == ot) {
                                uint64_t fbit = 1ULL << of, tbit = 1ULL << ot;
                                uint64_t nw = w_turn ? ((w ^ fbit) | tbit) : (w & ~tbit);
                                uint64_t nb = w_turn ? (b & ~tbit) : ((b ^ fbit) | tbit);
                                auto cc = SPEC.canonicalize(nw, nb);
                                uint32_t cphi = 1, cdelta = 1;
                                if (tt_.probe(cc.w, cc.b, !w_turn, cphi, cdelta) && cdelta == 0) {
                                    chosen = i;
                                    return;
                                }
                            }
                        }
                    }
                    for (int i = 0; i < nm; ++i) {
                        uint64_t fbit = 1ULL << moves[i].from;
                        uint64_t tbit = 1ULL << moves[i].to;
                        uint64_t nw = w_turn ? ((w ^ fbit) | tbit) : (w & ~tbit);
                        uint64_t nb = w_turn ? (b & ~tbit) : ((b ^ fbit) | tbit);
                        if ((nw & SPEC.WHITE_GOAL_MASK) || !nb) {
                            if (white_wins) { chosen = i; return; }
                            continue;
                        }
                        if ((nb & SPEC.BLACK_GOAL_MASK) || !nw) {
                            if (!white_wins) { chosen = i; return; }
                            continue;
                        }
                        if (use_race_) {
                            int rw = SPEC.race_winner(nw, nb, !w_turn);
                            if ((rw == 1 && white_wins) || (rw == -1 && !white_wins)) {
                                chosen = i; return;
                            }
                        }
                        auto cc = SPEC.canonicalize(nw, nb);
                        uint32_t cphi = 1, cdelta = 1;
                        if (tt_.probe(cc.w, cc.b, !w_turn, cphi, cdelta) && cdelta == 0) {
                            chosen = i;
                            return;
                        }
                    }
                };
                find_chosen();
                if (chosen < 0) {
                    // Child was evicted or solved via nm==0: check each child directly via mid()
                    uint64_t saved_max = max_nodes_;
                    max_nodes_ = 0;
                    for (int i = 0; i < nm; ++i) {
                        uint64_t fbit = 1ULL << moves[i].from;
                        uint64_t tbit = 1ULL << moves[i].to;
                        uint64_t nw = w_turn ? ((w ^ fbit) | tbit) : (w & ~tbit);
                        uint64_t nb = w_turn ? (b & ~tbit) : ((b ^ fbit) | tbit);
                        auto r = mid(nw, nb, !w_turn, INF, INF, false);
                        if (r.second == 0) {
                            chosen = i;
                            break;
                        }
                    }
                    max_nodes_ = saved_max;
                }
                if (chosen < 0) {
                    std::cerr << "Proof export: NO winning move found at winner node!\n";
                    return false;
                }
                visited.insert(key);
                out << "W " << std::hex << w << " " << b << std::dec << " " << (w_turn ? 1 : 0)
                    << " " << (int)moves[chosen].from << " " << (int)moves[chosen].to << "\n";
                ++exported;
                uint64_t fbit = 1ULL << moves[chosen].from;
                uint64_t tbit = 1ULL << moves[chosen].to;
                uint64_t nw = w_turn ? ((w ^ fbit) | tbit) : (w & ~tbit);
                uint64_t nb = w_turn ? (b & ~tbit) : ((b ^ fbit) | tbit);
                return self(self, nw, nb, !w_turn);
            } else {
                // Loser to move: ALL legal moves must lead to a winner win!
                visited.insert(key);
                // Generate ALL legal moves (even non-forced ones? Wait: verifier checks ALL legal moves,
                // and any non-forced move when opponent is on penult rank loses in 1 ply immediately,
                // which the verifier handles at the next node!)
                // So we emit all legal moves by expanding every legal move!
                typename BoardSpec<R, C>::Move moves[48];
                int nm = gen_all_legal_moves(w, b, w_turn, moves);
                // Deduplicate canonical children so DAG stays compact
                std::vector<std::pair<uint64_t, uint64_t>> nexts;
                for (int i = 0; i < nm; ++i) {
                    uint64_t fbit = 1ULL << moves[i].from;
                    uint64_t tbit = 1ULL << moves[i].to;
                    uint64_t nw = w_turn ? ((w ^ fbit) | tbit) : (w & ~tbit);
                    uint64_t nb = w_turn ? (b & ~tbit) : ((b ^ fbit) | tbit);
                    auto cc = SPEC.canonicalize(nw, nb);
                    bool dup = false;
                    for (auto& pr : nexts) {
                        auto pc = SPEC.canonicalize(pr.first, pr.second);
                        if (pc.w == cc.w && pc.b == cc.b) { dup = true; break; }
                    }
                    if (!dup) nexts.push_back({nw, nb});
                }
                for (auto& [nw, nb] : nexts) {
                    if (!self(self, nw, nb, !w_turn)) return false;
                }
                return true;
            }
        };

        bool ok = dump_node(dump_node, w0, b0, true);
        out << "# TOTAL_WINNER_NODES " << exported << "\n";
        std::printf("Proof export %s: %llu winner nodes written to %s\n",
                    ok ? "SUCCEEDED" : "FAILED", (unsigned long long)exported, path.c_str());
        return ok;
    }

private:
    TranspositionTable tt_;
    bool use_race_;
    uint64_t nodes_ = 0;
    uint64_t race_hits_ = 0;
    uint64_t max_nodes_ = 0;
    std::chrono::steady_clock::time_point start_time_;
    std::chrono::steady_clock::time_point last_report_;

    static inline uint32_t add_sat(uint32_t a, uint32_t b) {
        uint64_t s = (uint64_t)a + (uint64_t)b;
        return s >= INF ? INF : (uint32_t)s;
    }

    static int gen_all_legal_moves(uint64_t w, uint64_t b, bool w_turn, typename BoardSpec<R, C>::Move* out) {
        int n = 0;
        uint64_t occ = w | b;
        uint64_t empty = BoardSpec<R, C>::ALL_MASK & ~occ;
        if (w_turn) {
            uint64_t caps_l = ((w & BoardSpec<R, C>::NOT_COL_0) << (C - 1)) & b;
            uint64_t caps_r = ((w & BoardSpec<R, C>::NOT_COL_LAST) << (C + 1)) & b;
            uint64_t q_f = (w << C) & empty;
            uint64_t q_l = ((w & BoardSpec<R, C>::NOT_COL_0) << (C - 1)) & empty;
            uint64_t q_r = ((w & BoardSpec<R, C>::NOT_COL_LAST) << (C + 1)) & empty;
            auto emit = [&](uint64_t mask, int delta, uint8_t cap) {
                while (mask) {
                    int to = std::countr_zero(mask);
                    mask &= mask - 1;
                    out[n++] = {(uint8_t)(to - delta), (uint8_t)to, cap};
                }
            };
            emit(caps_l, C - 1, 1); emit(caps_r, C + 1, 1);
            emit(q_f, C, 0); emit(q_l, C - 1, 0); emit(q_r, C + 1, 0);
        } else {
            uint64_t caps_l = ((b & BoardSpec<R, C>::NOT_COL_0) >> (C + 1)) & w;
            uint64_t caps_r = ((b & BoardSpec<R, C>::NOT_COL_LAST) >> (C - 1)) & w;
            uint64_t q_f = (b >> C) & empty;
            uint64_t q_l = ((b & BoardSpec<R, C>::NOT_COL_0) >> (C + 1)) & empty;
            uint64_t q_r = ((b & BoardSpec<R, C>::NOT_COL_LAST) >> (C - 1)) & empty;
            auto emit = [&](uint64_t mask, int delta, uint8_t cap) {
                while (mask) {
                    int to = std::countr_zero(mask);
                    mask &= mask - 1;
                    out[n++] = {(uint8_t)(to + delta), (uint8_t)to, cap};
                }
            };
            emit(caps_l, C + 1, 1); emit(caps_r, C - 1, 1);
            emit(q_f, C, 0); emit(q_l, C + 1, 0); emit(q_r, C - 1, 0);
        }
        return n;
    }

    // Terminal evaluation in dual df-pn form:
    //   phi=0, delta=INF means side-to-move WINS!
    //   phi=INF, delta=0 means side-to-move LOSES!
    bool eval_terminal(uint64_t w, uint64_t b, bool w_turn, uint32_t& phi, uint32_t& delta) {
        if ((w & SPEC.WHITE_GOAL_MASK) || !b) {
            if (w_turn) { phi = 0; delta = INF; }
            else        { phi = INF; delta = 0; }
            return true;
        }
        if ((b & SPEC.BLACK_GOAL_MASK) || !w) {
            if (!w_turn) { phi = 0; delta = INF; }
            else         { phi = INF; delta = 0; }
            return true;
        }
        // 1-ply immediate win (pawn on penultimate rank)
        if (w_turn && (w & SPEC.WHITE_PENULT_MASK)) {
            phi = 0; delta = INF;
            return true;
        }
        if (!w_turn && (b & SPEC.BLACK_PENULT_MASK)) {
            phi = 0; delta = INF;
            return true;
        }
        // 3-ply unstoppable pawn win
        if (SPEC.has_3ply_win(w, b, w_turn)) {
            phi = 0; delta = INF;
            return true;
        }
        // Race pattern check
        if (use_race_) {
            int rw = SPEC.race_winner(w, b, w_turn);
            if (rw != 0) {
                ++race_hits_;
                bool stm_wins = (rw == 1) == w_turn;
                if (stm_wins) { phi = 0; delta = INF; }
                else          { phi = INF; delta = 0; }
                return true;
            }
        }
        return false;
    }

    struct Child {
        uint64_t w, b;
        typename BoardSpec<R, C>::Canon canon;
        uint8_t from, to;
        uint32_t phi, delta;
    };

    std::pair<uint32_t, uint32_t> mid(uint64_t w, uint64_t b, bool w_turn, uint32_t th_phi, uint32_t th_delta, bool is_root = false) {
        if (max_nodes_ && nodes_ >= max_nodes_) return {1, 1};

        auto self_c = SPEC.canonicalize(w, b);
        uint32_t cur_phi = 1, cur_delta = 1;
        if (tt_.probe(self_c.w, self_c.b, w_turn, cur_phi, cur_delta)) {
            if (cur_phi >= th_phi || cur_delta >= th_delta || cur_phi == 0 || cur_delta == 0) {
                return {cur_phi, cur_delta};
            }
        }

        if (eval_terminal(w, b, w_turn, cur_phi, cur_delta)) {
            tt_.store(self_c.w, self_c.b, w_turn, cur_phi, cur_delta, 1, 255, 255);
            return {cur_phi, cur_delta};
        }

        typename BoardSpec<R, C>::Move moves[48];
        int nm = SPEC.gen_moves(w, b, w_turn, moves);
        if (nm == 0) {
            // Forced defense failed (opponent has unstoppable threat on penultimate rank)
            tt_.store(self_c.w, self_c.b, w_turn, INF, 0, 1, 255, 255);
            return {INF, 0};
        }

        ++nodes_;

        Child children[48];
        int nc = 0;
        for (int i = 0; i < nm; ++i) {
            uint64_t fbit = 1ULL << moves[i].from;
            uint64_t tbit = 1ULL << moves[i].to;
            uint64_t nw = w_turn ? ((w ^ fbit) | tbit) : (w & ~tbit);
            uint64_t nb = w_turn ? (b & ~tbit) : ((b ^ fbit) | tbit);
            auto cc = SPEC.canonicalize(nw, nb);
            bool dup = false;
            for (int j = 0; j < nc; ++j) {
                if (children[j].canon.w == cc.w && children[j].canon.b == cc.b) {
                    dup = true;
                    break;
                }
            }
            if (dup) continue;
            uint32_t cphi = 1, cdelta = 1;
            if (!tt_.probe(cc.w, cc.b, !w_turn, cphi, cdelta)) {
                if (eval_terminal(nw, nb, !w_turn, cphi, cdelta)) {
                    tt_.store(cc.w, cc.b, !w_turn, cphi, cdelta, 1, 255, 255);
                }
            }
            if (cdelta == 0) {
                tt_.store(self_c.w, self_c.b, w_turn, 0, INF, 1, moves[i].from, moves[i].to);
                return {0, INF};
            }
            children[nc++] = {nw, nb, cc, moves[i].from, moves[i].to, cphi, cdelta};
        }

        uint64_t start_nodes = nodes_;
        while (true) {
            if (max_nodes_ && nodes_ >= max_nodes_) return {1, 1};

            uint32_t min_delta = INF;
            uint32_t second_delta = INF;
            uint32_t sum_phi = 0;
            int best_idx = -1;

            for (int i = 0; i < nc; ++i) {
                uint32_t cphi = children[i].phi;
                uint32_t cdelta = children[i].delta;

                sum_phi = add_sat(sum_phi, cphi);
                if (cdelta < min_delta) {
                    second_delta = min_delta;
                    min_delta = cdelta;
                    best_idx = i;
                } else if (cdelta < second_delta) {
                    second_delta = cdelta;
                }
                if (cdelta == 0) {
                    sum_phi = INF;
                    min_delta = 0;
                    best_idx = i;
                    break;
                }
            }

            uint32_t new_phi = min_delta;
            uint32_t new_delta = sum_phi;

            if (is_root || (nodes_ & 0x3FFFF) == 0) {
                auto now = std::chrono::steady_clock::now();
                double since = std::chrono::duration<double>(now - last_report_).count();
                if (since >= 2.0 || (is_root && (new_phi == 0 || new_delta == 0))) {
                    last_report_ = now;
                    double elapsed = std::chrono::duration<double>(now - start_time_).count();
                    std::printf("[%6.1fs] %dx%d nodes=%llu (%.0f/s) race=%llu tt=%.1f%% cur=(%u,%u)\n",
                                elapsed, R, C, (unsigned long long)nodes_,
                                elapsed > 0 ? nodes_ / elapsed : 0.0,
                                (unsigned long long)race_hits_,
                                100.0 * tt_.used_entries() / tt_.capacity_entries(),
                                new_phi, new_delta);
                    std::fflush(stdout);
                }
            }

            if (new_phi >= th_phi || new_delta >= th_delta || new_phi == 0 || new_delta == 0) {
                uint32_t work = (uint32_t)std::min<uint64_t>(nodes_ - start_nodes + 1, 100000000ULL);
                uint8_t bf = (best_idx >= 0) ? children[best_idx].from : 255;
                uint8_t bt = (best_idx >= 0) ? children[best_idx].to : 255;
                tt_.store(self_c.w, self_c.b, w_turn, new_phi, new_delta, work, bf, bt);
                return {new_phi, new_delta};
            }

            Child& best = children[best_idx];
            uint32_t child_th_phi = (th_delta == INF) ? INF : (th_delta - (sum_phi - best.phi));
            uint32_t inflated_second = second_delta;
            if (second_delta < INF) {
                uint64_t inf2 = (uint64_t)second_delta + (second_delta >> 2) + 1;
                inflated_second = inf2 >= INF ? INF : (uint32_t)inf2;
            }
            uint32_t child_th_delta = std::min(th_phi, inflated_second);

            auto cres = mid(best.w, best.b, !w_turn, child_th_phi, child_th_delta, false);
            best.phi = cres.first;
            best.delta = cres.second;
        }
    }
};

template <int R, int C>
static int run_board(size_t tt_mb, uint64_t max_nodes, bool use_race, const std::string& proof_path) {
    std::printf("=== Solving Breakthrough %d rows x %d cols (tt=%zuMB, race=%d) ===\n",
                R, C, tt_mb, use_race ? 1 : 0);
    std::fflush(stdout);
    BreakthroughSolver<R, C> solver(tt_mb, use_race);
    auto res = solver.solve(max_nodes);
    std::printf("RESULT %dx%d: %s | nodes=%llu race_hits=%llu time=%.3fs (%.0f nodes/s)\n",
                R, C,
                !res.solved ? "UNRESOLVED" : (res.white_wins ? "WHITE (P1) WINS" : "BLACK (P2) WINS"),
                (unsigned long long)res.nodes, (unsigned long long)res.race_hits,
                res.seconds, res.seconds > 0 ? res.nodes / res.seconds : 0.0);
    if (res.solved && !proof_path.empty()) {
        if (!solver.export_proof(proof_path, res.white_wins)) return 2;
    }
    return 0;
}

int main(int argc, char** argv) {
    int rows = 5, cols = 5;
    size_t tt_mb = 512;
    uint64_t max_nodes = 0;
    bool use_race = true;
    std::string proof_path;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--rows" && i + 1 < argc) rows = std::stoi(argv[++i]);
        else if (a == "--cols" && i + 1 < argc) cols = std::stoi(argv[++i]);
        else if (a == "--tt" && i + 1 < argc) tt_mb = std::stoull(argv[++i]);
        else if (a == "--max-nodes" && i + 1 < argc) max_nodes = std::stoull(argv[++i]);
        else if (a == "--no-race") use_race = false;
        else if (a == "--proof" && i + 1 < argc) proof_path = argv[++i];
    }

    int key = rows * 100 + cols;
    switch (key) {
        case 404: return run_board<4, 4>(tt_mb, max_nodes, use_race, proof_path);
        case 405: return run_board<4, 5>(tt_mb, max_nodes, use_race, proof_path);
        case 406: return run_board<4, 6>(tt_mb, max_nodes, use_race, proof_path);
        case 504: return run_board<5, 4>(tt_mb, max_nodes, use_race, proof_path);
        case 505: return run_board<5, 5>(tt_mb, max_nodes, use_race, proof_path);
        case 506: return run_board<5, 6>(tt_mb, max_nodes, use_race, proof_path);
        case 507: return run_board<5, 7>(tt_mb, max_nodes, use_race, proof_path);
        case 603: return run_board<6, 3>(tt_mb, max_nodes, use_race, proof_path);
        case 604: return run_board<6, 4>(tt_mb, max_nodes, use_race, proof_path);
        case 605: return run_board<6, 5>(tt_mb, max_nodes, use_race, proof_path);
        case 606: return run_board<6, 6>(tt_mb, max_nodes, use_race, proof_path);
        case 607: return run_board<6, 7>(tt_mb, max_nodes, use_race, proof_path);
        case 703: return run_board<7, 3>(tt_mb, max_nodes, use_race, proof_path);
        case 704: return run_board<7, 4>(tt_mb, max_nodes, use_race, proof_path);
        case 705: return run_board<7, 5>(tt_mb, max_nodes, use_race, proof_path);
        case 706: return run_board<7, 6>(tt_mb, max_nodes, use_race, proof_path);
        case 707: return run_board<7, 7>(tt_mb, max_nodes, use_race, proof_path);
        default:
            std::cerr << "Unsupported board size " << rows << "x" << cols << "\n";
            return 1;
    }
}
