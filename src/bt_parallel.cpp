// 16-Thread Parallel Shared-TT Virtual-Loss df-pn Breakthrough Solver
#include "breakthrough.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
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

struct alignas(64) PaddedLock {
    std::atomic_flag flag = ATOMIC_FLAG_INIT;
};

class StripedTT {
public:
    static constexpr size_t NUM_STRIPES = 16384;

    explicit StripedTT(size_t mb) : locks_(NUM_STRIPES) {
        size_t bytes = mb * 1024ULL * 1024ULL;
        size_t num_buckets = bytes / sizeof(TTBucket);
        size_t p2 = 1;
        while ((p2 << 1) <= num_buckets) p2 <<= 1;
        mask_ = p2 - 1;
        buckets_.resize(p2);
        std::memset(buckets_.data(), 0, p2 * sizeof(TTBucket));
    }

    size_t capacity_entries() const { return (mask_ + 1) * 4; }
    size_t allocated_bytes() const { return (mask_ + 1) * sizeof(TTBucket); }
    size_t allocated_mb() const { return allocated_bytes() / (1024ULL * 1024ULL); }
    size_t used_entries() const { return used_.load(std::memory_order_relaxed); }

    bool probe(uint64_t w, uint64_t b, bool w_turn, uint32_t& phi, uint32_t& delta,
               uint8_t* best_from = nullptr, uint8_t* best_to = nullptr) const {
        uint64_t h = hash_pos(w, b, w_turn);
        size_t idx = h & mask_;
        auto& lk = locks_[idx & (NUM_STRIPES - 1)].flag;
        while (lk.test_and_set(std::memory_order_acquire)) {}
        const TTBucket& bk = buckets_[idx];
        uint8_t turn_bit = w_turn ? 4 : 0;
        bool found = false;
        for (int i = 0; i < 4; ++i) {
            uint8_t f = bk.e[i].flags;
            if ((f & 5) == (1 | turn_bit) && bk.e[i].w == w && bk.e[i].b == b) {
                phi = bk.e[i].phi;
                delta = bk.e[i].delta;
                if (best_from) *best_from = bk.e[i].best_from;
                if (best_to) *best_to = bk.e[i].best_to;
                found = true;
                break;
            }
        }
        lk.clear(std::memory_order_release);
        return found;
    }

    void store(uint64_t w, uint64_t b, bool w_turn, uint32_t phi, uint32_t delta,
               uint32_t work, uint8_t best_from, uint8_t best_to) {
        uint64_t h = hash_pos(w, b, w_turn);
        size_t idx = h & mask_;
        auto& lk = locks_[idx & (NUM_STRIPES - 1)].flag;
        while (lk.test_and_set(std::memory_order_acquire)) {}
        TTBucket& bk = buckets_[idx];
        uint8_t turn_bit = w_turn ? 4 : 0;
        bool is_solved = (phi == 0 || delta == 0);
        int victim = -1;
        uint32_t min_prio = UINT32_MAX;

        for (int i = 0; i < 4; ++i) {
            uint8_t f = bk.e[i].flags;
            if (!(f & 1)) {
                victim = i;
                used_.fetch_add(1, std::memory_order_relaxed);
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
                    lk.clear(std::memory_order_release);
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
                lk.clear(std::memory_order_release);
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
        lk.clear(std::memory_order_release);
    }

private:
    std::vector<TTBucket> buckets_;
    mutable std::vector<PaddedLock> locks_;
    size_t mask_ = 0;
    std::atomic<size_t> used_{0};
};

template <int R, int C>
class ParallelBreakthroughSolver {
public:
    static constexpr BoardSpec<R, C> SPEC{};
    static constexpr size_t INFLIGHT_SIZE = 65536;

    ParallelBreakthroughSolver(size_t tt_mb, int num_threads)
        : tt_(tt_mb), num_threads_(num_threads), inflight_(INFLIGHT_SIZE) {
        for (size_t i = 0; i < INFLIGHT_SIZE; ++i) inflight_[i].store(0, std::memory_order_relaxed);
    }

    size_t tt_allocated_mb() const { return tt_.allocated_mb(); }

    struct Result {
        bool white_wins;
        bool solved;
        uint64_t nodes;
        uint64_t race_hits;
        double seconds;
    };

    Result solve(uint64_t max_nodes = 0, uint64_t start_w = 0, uint64_t start_b = 0, bool start_wt = true) {
        total_nodes_.store(0);
        total_race_.store(0);
        done_.store(false);
        max_nodes_ = max_nodes;
        start_time_ = std::chrono::steady_clock::now();

        uint64_t w0 = (start_w | start_b) ? start_w : SPEC.init_white();
        uint64_t b0 = (start_w | start_b) ? start_b : SPEC.init_black();
        bool wt0 = (start_w | start_b) ? start_wt : true;

        std::vector<std::thread> workers;
        for (int tid = 0; tid < num_threads_; ++tid) {
            workers.emplace_back([this, tid, w0, b0, wt0]() {
                uint64_t local_nodes = 0;
                uint64_t local_race = 0;
                auto res = mid(w0, b0, wt0, INF, INF, tid, local_nodes, local_race, tid == 0);
                total_nodes_.fetch_add(local_nodes, std::memory_order_relaxed);
                total_race_.fetch_add(local_race, std::memory_order_relaxed);
                if (res.first == 0 || res.second == 0) {
                    done_.store(true, std::memory_order_release);
                }
            });
        }
        for (auto& t : workers) t.join();

        auto c0 = SPEC.canonicalize(w0, b0);
        uint32_t phi = 1, delta = 1;
        tt_.probe(c0.w, c0.b, wt0, phi, delta);

        auto now = std::chrono::steady_clock::now();
        double secs = std::chrono::duration<double>(now - start_time_).count();
        bool solved = (phi == 0 || delta == 0);
        // If wt0 == true (White to move): phi == 0 means White wins!
        // If wt0 == false (Black to move): phi == 0 means Black wins, delta == 0 means White wins!
        bool white_wins = wt0 ? (phi == 0) : (delta == 0);
        return {white_wins, solved, total_nodes_.load(), total_race_.load(), secs};
    }

    // Compact binary proof export (BTP2 format) atomically via <path>.tmp -> <path>:
    // Header (24 bytes): magic "BTP2" (4B), uint8 R, uint8 C, uint8 white_wins, uint8 start_wt, uint64 start_w, uint64 start_b
    // Entries (20 bytes): uint64 w, uint64 b, uint8 wt, uint8 from, uint8 to, uint8 pad
    bool export_proof_bin(const std::string& path, bool white_wins,
                          uint64_t start_w = 0, uint64_t start_b = 0, bool start_wt = true) {
        uint64_t w0 = (start_w | start_b) ? start_w : SPEC.init_white();
        uint64_t b0 = (start_w | start_b) ? start_b : SPEC.init_black();
        bool wt0 = (start_w | start_b) ? start_wt : true;

        std::string tmp_path = path + ".tmp";
        std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        uint8_t hdr[24];
        hdr[0] = 'B'; hdr[1] = 'T'; hdr[2] = 'P'; hdr[3] = '2';
        hdr[4] = (uint8_t)R;
        hdr[5] = (uint8_t)C;
        hdr[6] = (uint8_t)(white_wins ? 1 : 0);
        hdr[7] = (uint8_t)(wt0 ? 1 : 0);
        std::memcpy(hdr + 8, &w0, 8);
        std::memcpy(hdr + 16, &b0, 8);
        out.write(reinterpret_cast<const char*>(hdr), 24);

        auto write_entry = [&](uint64_t w, uint64_t b, bool wt, int from, int to) {
            uint8_t buf[20];
            std::memcpy(buf, &w, 8);
            std::memcpy(buf + 8, &b, 8);
            buf[16] = wt ? 1 : 0;
            buf[17] = (uint8_t)from;
            buf[18] = (uint8_t)to;
            buf[19] = 0;
            out.write(reinterpret_cast<const char*>(buf), 20);
        };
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
        uint64_t dummy_n = 0, dummy_r = 0;
        done_.store(false);
        max_nodes_ = 0;

        auto dump_node = [&](auto& self, uint64_t w, uint64_t b, bool w_turn) -> bool {
            if ((w & SPEC.WHITE_GOAL_MASK) || !b) return white_wins;
            if ((b & SPEC.BLACK_GOAL_MASK) || !w) return !white_wins;

            auto cw = SPEC.canonicalize(w, b);
            Key key{cw.w, cw.b, w_turn};
            if (visited.count(key)) return true;

            bool winner_turn = (w_turn == white_wins);
            if (winner_turn) {
                if (w_turn && (w & SPEC.WHITE_PENULT_MASK)) {
                    int from = std::countr_zero(w & SPEC.WHITE_PENULT_MASK);
                    int fc = from % C;
                    int to = !((w | b) & (1ULL << (from + C))) ? (from + C) : (fc > 0 ? from + C - 1 : from + C + 1);
                    visited.insert(key);
                    write_entry(w, b, true, from, to);
                    ++exported;
                    return true;
                }
                if (!w_turn && (b & SPEC.BLACK_PENULT_MASK)) {
                    int from = std::countr_zero(b & SPEC.BLACK_PENULT_MASK);
                    int fc = from % C;
                    int to = !((w | b) & (1ULL << (from - C))) ? (from - C) : (fc > 0 ? from - C - 1 : from - C + 1);
                    visited.insert(key);
                    write_entry(w, b, false, from, to);
                    ++exported;
                    return true;
                }
                {
                    int f3 = -1, t3 = -1;
                    if (SPEC.has_3ply_win(w, b, w_turn, &f3, &t3)) {
                        visited.insert(key);
                        write_entry(w, b, w_turn, f3, t3);
                        ++exported;
                        uint64_t nw = w_turn ? ((w ^ (1ULL << f3)) | (1ULL << t3)) : (w & ~(1ULL << t3));
                        uint64_t nb = w_turn ? (b & ~(1ULL << t3)) : ((b ^ (1ULL << f3)) | (1ULL << t3));
                        return self(self, nw, nb, !w_turn);
                    }
                }
                {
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
                                    int col = sq % C, top_sq = sq;
                                    for (int rr = R - 2; rr > sq / C; --rr)
                                        if (w & (1ULL << (rr * C + col))) { top_sq = rr * C + col; break; }
                                    from = top_sq; to = top_sq + C; break;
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
                                    int col = sq % C, bot_sq = sq;
                                    for (int rr = 1; rr < sq / C; ++rr)
                                        if (b & (1ULL << (rr * C + col))) { bot_sq = rr * C + col; break; }
                                    from = bot_sq; to = bot_sq - C; break;
                                }
                            }
                        }
                        if (from >= 0) {
                            visited.insert(key);
                            write_entry(w, b, w_turn, from, to);
                            ++exported;
                            uint64_t nw = w_turn ? ((w ^ (1ULL << from)) | (1ULL << to)) : (w & ~(1ULL << to));
                            uint64_t nb = w_turn ? (b & ~(1ULL << to)) : ((b ^ (1ULL << from)) | (1ULL << to));
                            return self(self, nw, nb, !w_turn);
                        }
                    }
                }

                typename BoardSpec<R, C>::Move moves[96];
                int nm = SPEC.gen_moves(w, b, w_turn, moves);
                int chosen = -1;
                for (int i = 0; i < nm; ++i) {
                    uint64_t fb = 1ULL << moves[i].from, tb = 1ULL << moves[i].to;
                    uint64_t nw = w_turn ? ((w ^ fb) | tb) : (w & ~tb);
                    uint64_t nb = w_turn ? (b & ~tb) : ((b ^ fb) | tb);
                    if ((nw & SPEC.WHITE_GOAL_MASK) || !nb) { if (white_wins) { chosen = i; break; } continue; }
                    if ((nb & SPEC.BLACK_GOAL_MASK) || !nw) { if (!white_wins) { chosen = i; break; } continue; }
                    int rw = SPEC.race_winner(nw, nb, !w_turn);
                    if ((rw == 1 && white_wins) || (rw == -1 && !white_wins)) { chosen = i; break; }
                    auto cc = SPEC.canonicalize(nw, nb);
                    uint32_t cphi = 1, cdelta = 1;
                    if (tt_.probe(cc.w, cc.b, !w_turn, cphi, cdelta) && cdelta == 0) {
                        chosen = i; break;
                    }
                }
                if (chosen < 0) {
                    for (int i = 0; i < nm; ++i) {
                        uint64_t fb = 1ULL << moves[i].from, tb = 1ULL << moves[i].to;
                        uint64_t nw = w_turn ? ((w ^ fb) | tb) : (w & ~tb);
                        uint64_t nb = w_turn ? (b & ~tb) : ((b ^ fb) | tb);
                        auto r = mid(nw, nb, !w_turn, INF, INF, 0, dummy_n, dummy_r, false);
                        if (r.second == 0) { chosen = i; break; }
                    }
                }
                if (chosen < 0) {
                    std::cerr << "Binary proof export FAILED: no winning move at winner node!\n";
                    return false;
                }
                visited.insert(key);
                write_entry(w, b, w_turn, moves[chosen].from, moves[chosen].to);
                ++exported;
                uint64_t fb = 1ULL << moves[chosen].from, tb = 1ULL << moves[chosen].to;
                uint64_t nw = w_turn ? ((w ^ fb) | tb) : (w & ~tb);
                uint64_t nb = w_turn ? (b & ~tb) : ((b ^ fb) | tb);
                return self(self, nw, nb, !w_turn);
            } else {
                visited.insert(key);
                typename BoardSpec<R, C>::Move moves[96];
                int nm = gen_all_legal_moves(w, b, w_turn, moves);
                std::vector<std::pair<uint64_t, uint64_t>> nexts;
                for (int i = 0; i < nm; ++i) {
                    uint64_t fb = 1ULL << moves[i].from, tb = 1ULL << moves[i].to;
                    uint64_t nw = w_turn ? ((w ^ fb) | tb) : (w & ~tb);
                    uint64_t nb = w_turn ? (b & ~tb) : ((b ^ fb) | tb);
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

        bool ok = dump_node(dump_node, w0, b0, wt0);
        out.flush();
        out.close();
        if (!ok || out.fail()) {
            std::remove(tmp_path.c_str());
            std::fprintf(stderr, "Binary proof export FAILED (write/verify error) for %s\n", path.c_str());
            return false;
        }
        if (std::rename(tmp_path.c_str(), path.c_str()) != 0) {
            std::remove(tmp_path.c_str());
            std::fprintf(stderr, "Binary proof export FAILED (atomic rename error) for %s\n", path.c_str());
            return false;
        }
        std::printf("Binary proof export SUCCEEDED: %llu winner nodes written to %s (%.1f MB)\n",
                    (unsigned long long)exported, path.c_str(),
                    (24.0 + 20.0 * exported) / (1024.0 * 1024.0));
        return true;
    }

    bool export_proof(const std::string& path, bool white_wins) {
        std::string tmp_path = path + ".tmp";
        std::ofstream out(tmp_path, std::ios::trunc);
        if (!out) return false;
        out << "# Breakthrough Proof DAG\n";
        out << "BOARD " << R << " " << C << "\n";
        out << "WINNER " << (white_wins ? "WHITE" : "BLACK") << "\n";

        uint64_t w0 = SPEC.init_white();
        uint64_t b0 = SPEC.init_black();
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
        uint64_t dummy_n = 0, dummy_r = 0;
        done_.store(false);
        max_nodes_ = 0;

        auto dump_node = [&](auto& self, uint64_t w, uint64_t b, bool w_turn) -> bool {
            if ((w & SPEC.WHITE_GOAL_MASK) || !b) return white_wins;
            if ((b & SPEC.BLACK_GOAL_MASK) || !w) return !white_wins;

            auto cw = SPEC.canonicalize(w, b);
            Key key{cw.w, cw.b, w_turn};
            if (visited.count(key)) return true;

            bool winner_turn = (w_turn == white_wins);
            if (winner_turn) {
                // 1-ply win
                if (w_turn && (w & SPEC.WHITE_PENULT_MASK)) {
                    int from = std::countr_zero(w & SPEC.WHITE_PENULT_MASK);
                    int fc = from % C;
                    int to = -1;
                    if (!((w | b) & (1ULL << (from + C)))) to = from + C;
                    else if (fc > 0) to = from + C - 1;
                    else to = from + C + 1;
                    visited.insert(key);
                    out << "W " << std::hex << w << " " << b << std::dec << " 1 " << from << " " << to << "\n";
                    ++exported;
                    return true;
                }
                if (!w_turn && (b & SPEC.BLACK_PENULT_MASK)) {
                    int from = std::countr_zero(b & SPEC.BLACK_PENULT_MASK);
                    int fc = from % C;
                    int to = -1;
                    if (!((w | b) & (1ULL << (from - C)))) to = from - C;
                    else if (fc > 0) to = from - C - 1;
                    else to = from - C + 1;
                    visited.insert(key);
                    out << "W " << std::hex << w << " " << b << std::dec << " 0 " << from << " " << to << "\n";
                    ++exported;
                    return true;
                }
                // 3-ply win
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
                // Race win
                {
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
                                    int col = sq % C, top_sq = sq;
                                    for (int rr = R - 2; rr > sq / C; --rr)
                                        if (w & (1ULL << (rr * C + col))) { top_sq = rr * C + col; break; }
                                    from = top_sq; to = top_sq + C; break;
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
                                    int col = sq % C, bot_sq = sq;
                                    for (int rr = 1; rr < sq / C; ++rr)
                                        if (b & (1ULL << (rr * C + col))) { bot_sq = rr * C + col; break; }
                                    from = bot_sq; to = bot_sq - C; break;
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

                typename BoardSpec<R, C>::Move moves[96];
                int nm = SPEC.gen_moves(w, b, w_turn, moves);
                int chosen = -1;
                for (int i = 0; i < nm; ++i) {
                    uint64_t fb = 1ULL << moves[i].from, tb = 1ULL << moves[i].to;
                    uint64_t nw = w_turn ? ((w ^ fb) | tb) : (w & ~tb);
                    uint64_t nb = w_turn ? (b & ~tb) : ((b ^ fb) | tb);
                    if ((nw & SPEC.WHITE_GOAL_MASK) || !nb) { if (white_wins) { chosen = i; break; } continue; }
                    if ((nb & SPEC.BLACK_GOAL_MASK) || !nw) { if (!white_wins) { chosen = i; break; } continue; }
                    int rw = SPEC.race_winner(nw, nb, !w_turn);
                    if ((rw == 1 && white_wins) || (rw == -1 && !white_wins)) { chosen = i; break; }
                    auto cc = SPEC.canonicalize(nw, nb);
                    uint32_t cphi = 1, cdelta = 1;
                    if (tt_.probe(cc.w, cc.b, !w_turn, cphi, cdelta) && cdelta == 0) {
                        chosen = i; break;
                    }
                }
                if (chosen < 0) {
                    for (int i = 0; i < nm; ++i) {
                        uint64_t fb = 1ULL << moves[i].from, tb = 1ULL << moves[i].to;
                        uint64_t nw = w_turn ? ((w ^ fb) | tb) : (w & ~tb);
                        uint64_t nb = w_turn ? (b & ~tb) : ((b ^ fb) | tb);
                        auto r = mid(nw, nb, !w_turn, INF, INF, 0, dummy_n, dummy_r, false);
                        if (r.second == 0) { chosen = i; break; }
                    }
                }
                if (chosen < 0) {
                    std::cerr << "Proof export FAILED: no winning move at winner node!\n";
                    return false;
                }
                visited.insert(key);
                out << "W " << std::hex << w << " " << b << std::dec << " " << (w_turn ? 1 : 0)
                    << " " << (int)moves[chosen].from << " " << (int)moves[chosen].to << "\n";
                ++exported;
                uint64_t fb = 1ULL << moves[chosen].from, tb = 1ULL << moves[chosen].to;
                uint64_t nw = w_turn ? ((w ^ fb) | tb) : (w & ~tb);
                uint64_t nb = w_turn ? (b & ~tb) : ((b ^ fb) | tb);
                return self(self, nw, nb, !w_turn);
            } else {
                visited.insert(key);
                typename BoardSpec<R, C>::Move moves[96];
                int nm = gen_all_legal_moves(w, b, w_turn, moves);
                std::vector<std::pair<uint64_t, uint64_t>> nexts;
                for (int i = 0; i < nm; ++i) {
                    uint64_t fb = 1ULL << moves[i].from, tb = 1ULL << moves[i].to;
                    uint64_t nw = w_turn ? ((w ^ fb) | tb) : (w & ~tb);
                    uint64_t nb = w_turn ? (b & ~tb) : ((b ^ fb) | tb);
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
        out.flush();
        out.close();
        if (!ok || out.fail()) {
            std::remove(tmp_path.c_str());
            std::fprintf(stderr, "Proof export FAILED (write/verify error) for %s\n", path.c_str());
            return false;
        }
        if (std::rename(tmp_path.c_str(), path.c_str()) != 0) {
            std::remove(tmp_path.c_str());
            std::fprintf(stderr, "Proof export FAILED (atomic rename error) for %s\n", path.c_str());
            return false;
        }
        std::printf("Proof export SUCCEEDED: %llu winner nodes written to %s\n",
                    (unsigned long long)exported, path.c_str());
        return true;
    }

private:
    StripedTT tt_;
    int num_threads_;
    std::vector<std::atomic<uint16_t>> inflight_;
    std::atomic<uint64_t> total_nodes_{0};
    std::atomic<uint64_t> total_race_{0};
    std::atomic<bool> done_{false};
    uint64_t max_nodes_ = 0;
    std::chrono::steady_clock::time_point start_time_;
    std::chrono::steady_clock::time_point last_report_;

    static inline uint32_t add_sat(uint32_t a, uint32_t b) {
        if (a >= INF || b >= INF) return INF;
        uint64_t s = (uint64_t)a + (uint64_t)b;
        return s >= (INF - 1) ? (INF - 1) : (uint32_t)s;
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

    bool eval_terminal(uint64_t w, uint64_t b, bool w_turn, uint32_t& phi, uint32_t& delta, uint64_t& local_race) const {
        if ((w & SPEC.WHITE_GOAL_MASK) || !b) {
            if (w_turn) { phi = 0; delta = INF; } else { phi = INF; delta = 0; }
            return true;
        }
        if ((b & SPEC.BLACK_GOAL_MASK) || !w) {
            if (!w_turn) { phi = 0; delta = INF; } else { phi = INF; delta = 0; }
            return true;
        }
        if (w_turn && (w & SPEC.WHITE_PENULT_MASK)) { phi = 0; delta = INF; return true; }
        if (!w_turn && (b & SPEC.BLACK_PENULT_MASK)) { phi = 0; delta = INF; return true; }
        if (SPEC.has_3ply_win(w, b, w_turn)) { phi = 0; delta = INF; return true; }
        int rw = SPEC.race_winner(w, b, w_turn);
        if (rw != 0) {
            ++local_race;
            bool stm_wins = (rw == 1) == w_turn;
            if (stm_wins) { phi = 0; delta = INF; } else { phi = INF; delta = 0; }
            return true;
        }
        return false;
    }

    struct Child {
        uint64_t w, b;
        typename BoardSpec<R, C>::Canon canon;
        uint64_t h;
        uint8_t from, to;
        uint32_t phi, delta;
    };

    std::pair<uint32_t, uint32_t> mid(uint64_t w, uint64_t b, bool w_turn,
                                      uint32_t th_phi, uint32_t th_delta,
                                      int tid, uint64_t& local_nodes, uint64_t& local_race,
                                      bool is_root_reporter) {
        if (done_.load(std::memory_order_relaxed)) return {1, 1};

        auto self_c = SPEC.canonicalize(w, b);
        uint32_t cur_phi = 1, cur_delta = 1;
        if (tt_.probe(self_c.w, self_c.b, w_turn, cur_phi, cur_delta)) {
            if (cur_phi >= th_phi || cur_delta >= th_delta || cur_phi == 0 || cur_delta == 0) {
                return {cur_phi, cur_delta};
            }
        }

        if (eval_terminal(w, b, w_turn, cur_phi, cur_delta, local_race)) {
            tt_.store(self_c.w, self_c.b, w_turn, cur_phi, cur_delta, 1, 255, 255);
            return {cur_phi, cur_delta};
        }

        typename BoardSpec<R, C>::Move moves[96];
        int nm = SPEC.gen_moves(w, b, w_turn, moves);
        if (nm == 0) {
            tt_.store(self_c.w, self_c.b, w_turn, INF, 0, 1, 255, 255);
            return {INF, 0};
        }

        ++local_nodes;
        if ((local_nodes & 0xFFFF) == 0) {
            uint64_t tot = total_nodes_.fetch_add(local_nodes, std::memory_order_relaxed) + local_nodes;
            local_nodes = 0;
            total_race_.fetch_add(local_race, std::memory_order_relaxed);
            local_race = 0;
            if (max_nodes_ && tot >= max_nodes_) {
                done_.store(true, std::memory_order_relaxed);
                return {1, 1};
            }
        }

        Child children[96];
        int nc = 0;
        for (int i = 0; i < nm; ++i) {
            uint64_t fb = 1ULL << moves[i].from, tb = 1ULL << moves[i].to;
            uint64_t nw = w_turn ? ((w ^ fb) | tb) : (w & ~tb);
            uint64_t nb = w_turn ? (b & ~tb) : ((b ^ fb) | tb);
            auto cc = SPEC.canonicalize(nw, nb);
            bool dup = false;
            for (int j = 0; j < nc; ++j) {
                if (children[j].canon.w == cc.w && children[j].canon.b == cc.b) { dup = true; break; }
            }
            if (dup) continue;
            uint32_t cphi = 1, cdelta = 1;
            if (!tt_.probe(cc.w, cc.b, !w_turn, cphi, cdelta)) {
                if (eval_terminal(nw, nb, !w_turn, cphi, cdelta, local_race)) {
                    tt_.store(cc.w, cc.b, !w_turn, cphi, cdelta, 1, 255, 255);
                }
            }
            if (cdelta == 0) {
                tt_.store(self_c.w, self_c.b, w_turn, 0, INF, 1, moves[i].from, moves[i].to);
                return {0, INF};
            }
            children[nc++] = {nw, nb, cc, hash_pos(cc.w, cc.b, !w_turn), moves[i].from, moves[i].to, cphi, cdelta};
        }

        uint64_t start_tot = total_nodes_.load(std::memory_order_relaxed) + local_nodes;
        int iter_cnt = 0;
        while (true) {
            if (done_.load(std::memory_order_relaxed)) return {1, 1};
            bool do_refresh = (is_root_reporter || (iter_cnt & 7) == 7);
            ++iter_cnt;

            uint32_t min_delta = INF;
            uint32_t sum_phi = 0;
            int exact_best_idx = -1;

            // For parallel diversification: pick child with lowest virtual-loss-adjusted delta
            uint64_t best_eff = UINT64_MAX;
            uint32_t second_delta_for_chosen = INF;
            int chosen_idx = -1;

            for (int i = 0; i < nc; ++i) {
                if (do_refresh && children[i].phi != 0 && children[i].delta != 0) {
                    uint32_t tphi = 1, tdelta = 1;
                    if (tt_.probe(children[i].canon.w, children[i].canon.b, !w_turn, tphi, tdelta)) {
                        if (tphi == 0 || tdelta == 0 || tphi > children[i].phi || tdelta > children[i].delta) {
                            children[i].phi = tphi;
                            children[i].delta = tdelta;
                        }
                    }
                }
                uint32_t cphi = children[i].phi;
                uint32_t cdelta = children[i].delta;

                sum_phi = add_sat(sum_phi, cphi);
                if (cdelta < min_delta) {
                    min_delta = cdelta;
                    exact_best_idx = i;
                }
                if (cdelta == 0) {
                    sum_phi = INF;
                    min_delta = 0;
                    exact_best_idx = i;
                    break;
                }

                if (cdelta < INF) {
                    uint16_t inf_cnt = inflight_[children[i].h & (INFLIGHT_SIZE - 1)].load(std::memory_order_relaxed);
                    uint64_t vloss = (uint64_t)inf_cnt * ((cdelta >> 1) + 4);
                    // Small thread-dependent tie-break
                    uint64_t eff = (uint64_t)cdelta + vloss;
                    if (eff < best_eff || (eff == best_eff && ((i + tid) % nc) < ((chosen_idx + tid) % nc))) {
                        best_eff = eff;
                        chosen_idx = i;
                    }
                }
            }

            uint32_t new_phi = min_delta;
            uint32_t new_delta = sum_phi;

            if (is_root_reporter) {
                auto now = std::chrono::steady_clock::now();
                double since = std::chrono::duration<double>(now - last_report_).count();
                if (since >= 3.0 || new_phi == 0 || new_delta == 0) {
                    last_report_ = now;
                    double elapsed = std::chrono::duration<double>(now - start_time_).count();
                    uint64_t tot = total_nodes_.load(std::memory_order_relaxed) + local_nodes;
                    uint64_t tr = total_race_.load(std::memory_order_relaxed) + local_race;
                    std::printf("[%6.1fs] %dx%d (%dT) nodes=%llu (%.0f/s) race=%llu tt=%.1f%% root=(%u,%u)\n",
                                elapsed, R, C, num_threads_, (unsigned long long)tot,
                                elapsed > 0 ? tot / elapsed : 0.0,
                                (unsigned long long)tr,
                                100.0 * tt_.used_entries() / tt_.capacity_entries(),
                                new_phi, new_delta);
                    std::fflush(stdout);
                }
            }

            if (new_phi >= th_phi || new_delta >= th_delta || new_phi == 0 || new_delta == 0) {
                uint64_t cur_tot = total_nodes_.load(std::memory_order_relaxed) + local_nodes;
                uint32_t work = (uint32_t)std::min<uint64_t>(cur_tot >= start_tot ? (cur_tot - start_tot + 1) : 1, 100000000ULL);
                uint8_t bf = (exact_best_idx >= 0) ? children[exact_best_idx].from : 255;
                uint8_t bt = (exact_best_idx >= 0) ? children[exact_best_idx].to : 255;
                tt_.store(self_c.w, self_c.b, w_turn, new_phi, new_delta, work, bf, bt);
                return {new_phi, new_delta};
            }

            if (chosen_idx < 0) chosen_idx = exact_best_idx;
            // Find second smallest delta excluding chosen_idx
            for (int i = 0; i < nc; ++i) {
                if (i != chosen_idx && children[i].delta < second_delta_for_chosen) {
                    second_delta_for_chosen = children[i].delta;
                }
            }

            uint32_t child_th_phi = (th_delta == INF) ? INF : (th_delta - (sum_phi - children[chosen_idx].phi));
            uint32_t base_second = std::max(second_delta_for_chosen, children[chosen_idx].delta);
            uint32_t inflated_second = base_second;
            if (base_second < INF) {
                uint64_t inf2 = (uint64_t)base_second + (base_second >> 2) + 1;
                inflated_second = inf2 >= INF ? INF : (uint32_t)inf2;
            }
            uint32_t child_th_delta = std::min(th_phi, inflated_second);
            if (child_th_delta <= children[chosen_idx].delta) {
                // Chosen virtual-loss child exceeds th_phi; fall back to exact_best_idx
                chosen_idx = exact_best_idx;
                second_delta_for_chosen = INF;
                for (int i = 0; i < nc; ++i) {
                    if (i != chosen_idx && children[i].delta < second_delta_for_chosen) {
                        second_delta_for_chosen = children[i].delta;
                    }
                }
                child_th_phi = (th_delta == INF) ? INF : (th_delta - (sum_phi - children[chosen_idx].phi));
                if (second_delta_for_chosen < INF) {
                    uint64_t inf2 = (uint64_t)second_delta_for_chosen + (second_delta_for_chosen >> 2) + 1;
                    inflated_second = inf2 >= INF ? INF : (uint32_t)inf2;
                } else {
                    inflated_second = INF;
                }
                child_th_delta = std::min(th_phi, inflated_second);
            }

            Child& best = children[chosen_idx];
            size_t inf_slot = best.h & (INFLIGHT_SIZE - 1);
            inflight_[inf_slot].fetch_add(1, std::memory_order_relaxed);
            auto cres = mid(best.w, best.b, !w_turn, child_th_phi, child_th_delta, tid, local_nodes, local_race, false);
            inflight_[inf_slot].fetch_sub(1, std::memory_order_relaxed);

            if (!done_.load(std::memory_order_relaxed)) {
                best.phi = cres.first;
                best.delta = cres.second;
            }
        }
    }
};

template <int R, int C>
static int run_board(size_t tt_mb, int threads, uint64_t max_nodes,
                     const std::string& proof_path, const std::string& proof_bin_path,
                     int opening_idx) {
    BoardSpec<R, C> spec;
    uint64_t start_w = spec.init_white();
    uint64_t start_b = spec.init_black();
    bool start_wt = true;

    ParallelBreakthroughSolver<R, C> solver(tt_mb, threads);
    if (opening_idx >= 0) {
        typename BoardSpec<R, C>::Move moves[96];
        int nm = spec.gen_moves(start_w, start_b, true, moves);
        struct OpenMove { uint8_t from, to; uint64_t w, b; typename BoardSpec<R, C>::Canon c; };
        std::vector<OpenMove> uniq;
        for (int i = 0; i < nm; ++i) {
            uint64_t fb = 1ULL << moves[i].from, tb = 1ULL << moves[i].to;
            uint64_t nw = (start_w ^ fb) | tb;
            uint64_t nb = start_b & ~tb;
            auto cc = spec.canonicalize(nw, nb);
            bool dup = false;
            for (auto& u : uniq) if (u.c.w == cc.w && u.c.b == cc.b) { dup = true; break; }
            if (!dup) uniq.push_back({moves[i].from, moves[i].to, nw, nb, cc});
        }
        if (opening_idx >= (int)uniq.size()) {
            std::printf("Opening index %d out of range (total unique openings = %zu)\n", opening_idx, uniq.size());
            return 3;
        }
        auto& u = uniq[opening_idx];
        start_w = u.w;
        start_b = u.b;
        start_wt = false;
        std::printf("=== Parallel Breakthrough %dx%d opening %d/%zu: %d->%d (tt_req=%zuMB, tt_alloc=%zuMB, threads=%d) ===\n",
                    R, C, opening_idx, uniq.size(), (int)u.from, (int)u.to, tt_mb, solver.tt_allocated_mb(), threads);
    } else {
        std::printf("=== Parallel Breakthrough %d rows x %d cols (tt_req=%zuMB, tt_alloc=%zuMB, threads=%d) ===\n",
                    R, C, tt_mb, solver.tt_allocated_mb(), threads);
    }
    std::fflush(stdout);
    auto res = solver.solve(max_nodes, start_w, start_b, start_wt);
    std::printf("RESULT %dx%d (op=%d): %s | nodes=%llu race_hits=%llu time=%.3fs (%.0f nodes/s)\n",
                R, C, opening_idx,
                !res.solved ? "UNRESOLVED" : (res.white_wins ? "WHITE (P1) WINS" : "BLACK (P2) WINS"),
                (unsigned long long)res.nodes, (unsigned long long)res.race_hits,
                res.seconds, res.seconds > 0 ? res.nodes / res.seconds : 0.0);
    std::fflush(stdout);
    if (!res.solved) return 4;
    if (!proof_path.empty() && opening_idx < 0) {
        if (!solver.export_proof(proof_path, res.white_wins)) return 2;
    }
    if (!proof_bin_path.empty()) {
        if (!solver.export_proof_bin(proof_bin_path, res.white_wins, start_w, start_b, start_wt)) return 2;
    }
    return 0;
}

int main(int argc, char** argv) {
    int rows = 5, cols = 5, threads = 16, opening_idx = -1;
    size_t tt_mb = 4096;
    uint64_t max_nodes = 0;
    std::string proof_path, proof_bin_path;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--rows" && i + 1 < argc) rows = std::stoi(argv[++i]);
        else if (a == "--cols" && i + 1 < argc) cols = std::stoi(argv[++i]);
        else if (a == "--tt" && i + 1 < argc) tt_mb = std::stoull(argv[++i]);
        else if (a == "--threads" && i + 1 < argc) threads = std::stoi(argv[++i]);
        else if (a == "--max-nodes" && i + 1 < argc) max_nodes = std::stoull(argv[++i]);
        else if (a == "--proof" && i + 1 < argc) proof_path = argv[++i];
        else if (a == "--proof-bin" && i + 1 < argc) proof_bin_path = argv[++i];
        else if (a == "--opening-idx" && i + 1 < argc) opening_idx = std::stoi(argv[++i]);
    }

    int key = rows * 100 + cols;
    switch (key) {
        case 404: return run_board<4, 4>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 405: return run_board<4, 5>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 406: return run_board<4, 6>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 407: return run_board<4, 7>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 408: return run_board<4, 8>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 409: return run_board<4, 9>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 410: return run_board<4, 10>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 411: return run_board<4, 11>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 412: return run_board<4, 12>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 413: return run_board<4, 13>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 414: return run_board<4, 14>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 505: return run_board<5, 5>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 506: return run_board<5, 6>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 507: return run_board<5, 7>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 508: return run_board<5, 8>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 604: return run_board<6, 4>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 605: return run_board<6, 5>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 606: return run_board<6, 6>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 607: return run_board<6, 7>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 703: return run_board<7, 3>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 704: return run_board<7, 4>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 705: return run_board<7, 5>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 706: return run_board<7, 6>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 707: return run_board<7, 7>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 803: return run_board<8, 3>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 903: return run_board<9, 3>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 1003: return run_board<10, 3>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        case 1103: return run_board<11, 3>(tt_mb, threads, max_nodes, proof_path, proof_bin_path, opening_idx);
        default:
            std::cerr << "Unsupported board size " << rows << "x" << cols << "\n";
            return 1;
    }
}
