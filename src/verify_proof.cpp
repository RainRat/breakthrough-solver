// Standalone, zero-trust C++ verifier for Breakthrough proof DAGs.
// Uses a compact 20-byte/slot flat open-addressed hash table (~5 GB for 170M nodes)
// and intentionally shares NO headers or code with the solver.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

static inline uint64_t board_mask(int R, int C) {
    int n = R * C;
    return (n >= 64) ? ~0ULL : ((1ULL << n) - 1ULL);
}

static inline bool valid_dims(int R, int C) {
    return R >= 4 && C >= 3 && R * C <= 64;
}

static uint64_t mirror_board(uint64_t x, int R, int C) {
    uint64_t row_mask = (1ULL << C) - 1ULL;
    uint64_t res = 0;
    for (int r = 0; r < R; ++r) {
        uint64_t row = (x >> (r * C)) & row_mask;
        uint64_t rev = 0;
        for (int c = 0; c < C; ++c) {
            if (row & (1ULL << c)) rev |= (1ULL << (C - 1 - c));
        }
        res |= rev << (r * C);
    }
    return res;
}

static int mirror_sq(int sq, int C) {
    int r = sq / C, c = sq % C;
    return r * C + (C - 1 - c);
}

static inline uint64_t hash_key(uint64_t w, uint64_t b, bool wt) {
    uint64_t h = (w * 0x9E3779B97F4A7C15ULL) ^ (b * 0xBF58476D1CE4E5B9ULL) ^ (wt ? 0x94D049BB133111EBULL : 0ULL);
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ULL;
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBULL;
    return h ^ (h >> 31);
}

struct StateKey {
    uint64_t w, b;
    bool wt;
    bool operator==(const StateKey& o) const { return w == o.w && b == o.b && wt == o.wt; }
};

struct StateKeyHash {
    size_t operator()(const StateKey& k) const { return (size_t)hash_key(k.w, k.b, k.wt); }
};

static StateKey canon(uint64_t w, uint64_t b, bool wt, int R, int C, bool& mirrored) {
    uint64_t mw = mirror_board(w, R, C);
    if (mw < w) { mirrored = true; return {mw, mirror_board(b, R, C), wt}; }
    if (mw > w) { mirrored = false; return {w, b, wt}; }
    uint64_t mb = mirror_board(b, R, C);
    if (mb < b) { mirrored = true; return {mw, mb, wt}; }
    mirrored = false;
    return {w, b, wt};
}

// Compact 20-byte/slot open-addressed hash table storing both strategy moves and verified flags.
// meta bits:
//   bit 0: occupied
//   bit 1: wt (side to move)
//   bit 2: has_move
//   bit 3: verified
//   bits 8..15: from
//   bits 16..23: to
class FlatProofTable {
public:
    explicit FlatProofTable(size_t initial_cap_pow2 = 1024) {
        size_t p2 = 1024;
        while (p2 < initial_cap_pow2) p2 <<= 1;
        resize_table(p2);
    }

    size_t size() const { return count_; }

    void insert_move(uint64_t w, uint64_t b, bool wt, uint8_t frm, uint8_t to) {
        if ((count_ + 1) * 10 >= cap_ * 7) resize_table(cap_ << 1);
        size_t mask = cap_ - 1;
        size_t idx = (size_t)hash_key(w, b, wt) & mask;
        uint32_t wt_bit = wt ? 2U : 0U;
        while (true) {
            uint32_t m = meta_[idx];
            if (!(m & 1U)) {
                w_[idx] = w;
                b_[idx] = b;
                meta_[idx] = 1U | wt_bit | 4U | ((uint32_t)frm << 8) | ((uint32_t)to << 16);
                ++count_;
                return;
            }
            if ((m & 3U) == (1U | wt_bit) && w_[idx] == w && b_[idx] == b) {
                meta_[idx] = (m & ~0xFFFF00U) | 4U | ((uint32_t)frm << 8) | ((uint32_t)to << 16);
                return;
            }
            idx = (idx + 1) & mask;
        }
    }

    // Returns slot index or SIZE_MAX if not found
    size_t find(uint64_t w, uint64_t b, bool wt) const {
        size_t mask = cap_ - 1;
        size_t idx = (size_t)hash_key(w, b, wt) & mask;
        uint32_t wt_bit = wt ? 2U : 0U;
        while (true) {
            uint32_t m = meta_[idx];
            if (!(m & 1U)) return SIZE_MAX;
            if ((m & 3U) == (1U | wt_bit) && w_[idx] == w && b_[idx] == b) return idx;
            idx = (idx + 1) & mask;
        }
    }

    bool is_verified(uint64_t w, uint64_t b, bool wt) const {
        size_t idx = find(w, b, wt);
        return idx != SIZE_MAX && (meta_[idx] & 8U) != 0;
    }

    bool get_move(uint64_t w, uint64_t b, bool wt, int& frm, int& to) const {
        size_t idx = find(w, b, wt);
        if (idx == SIZE_MAX || !(meta_[idx] & 4U)) return false;
        frm = (int)((meta_[idx] >> 8) & 0xFFU);
        to = (int)((meta_[idx] >> 16) & 0xFFU);
        return true;
    }

    void mark_verified(uint64_t w, uint64_t b, bool wt) {
        if ((count_ + 1) * 10 >= cap_ * 7) resize_table(cap_ << 1);
        size_t mask = cap_ - 1;
        size_t idx = (size_t)hash_key(w, b, wt) & mask;
        uint32_t wt_bit = wt ? 2U : 0U;
        while (true) {
            uint32_t m = meta_[idx];
            if (!(m & 1U)) {
                w_[idx] = w;
                b_[idx] = b;
                meta_[idx] = 1U | wt_bit | 8U;
                ++count_;
                ++verified_count_;
                return;
            }
            if ((m & 3U) == (1U | wt_bit) && w_[idx] == w && b_[idx] == b) {
                if (!(m & 8U)) {
                    meta_[idx] |= 8U;
                    ++verified_count_;
                }
                return;
            }
            idx = (idx + 1) & mask;
        }
    }

    size_t verified_count() const { return verified_count_; }

private:
    std::vector<uint64_t> w_;
    std::vector<uint64_t> b_;
    std::vector<uint32_t> meta_;
    size_t cap_ = 0;
    size_t count_ = 0;
    size_t verified_count_ = 0;

    void resize_table(size_t new_cap) {
        std::vector<uint64_t> nw(new_cap, 0);
        std::vector<uint64_t> nb(new_cap, 0);
        std::vector<uint32_t> nm(new_cap, 0);
        size_t mask = new_cap - 1;
        for (size_t i = 0; i < cap_; ++i) {
            uint32_t m = meta_[i];
            if (!(m & 1U)) continue;
            bool wt = (m & 2U) != 0;
            size_t idx = (size_t)hash_key(w_[i], b_[i], wt) & mask;
            while (nm[idx] & 1U) idx = (idx + 1) & mask;
            nw[idx] = w_[i];
            nb[idx] = b_[i];
            nm[idx] = m;
        }
        w_.swap(nw);
        b_.swap(nb);
        meta_.swap(nm);
        cap_ = new_cap;
    }
};

static std::vector<std::pair<int, int>> gen_legal(uint64_t w, uint64_t b, bool wt, int R, int C) {
    std::vector<std::pair<int, int>> mv;
    mv.reserve(48);
    uint64_t occ = w | b;
    if (wt) {
        for (int r = 0; r < R - 1; ++r) {
            for (int c = 0; c < C; ++c) {
                int sq = r * C + c;
                if (!(w & (1ULL << sq))) continue;
                int tf = (r + 1) * C + c;
                if (!(occ & (1ULL << tf))) mv.push_back({sq, tf});
                if (c > 0) {
                    int tl = (r + 1) * C + (c - 1);
                    if (!(w & (1ULL << tl))) mv.push_back({sq, tl});
                }
                if (c + 1 < C) {
                    int tr = (r + 1) * C + (c + 1);
                    if (!(w & (1ULL << tr))) mv.push_back({sq, tr});
                }
            }
        }
    } else {
        for (int r = 1; r < R; ++r) {
            for (int c = 0; c < C; ++c) {
                int sq = r * C + c;
                if (!(b & (1ULL << sq))) continue;
                int tf = (r - 1) * C + c;
                if (!(occ & (1ULL << tf))) mv.push_back({sq, tf});
                if (c > 0) {
                    int tl = (r - 1) * C + (c - 1);
                    if (!(b & (1ULL << tl))) mv.push_back({sq, tl});
                }
                if (c + 1 < C) {
                    int tr = (r - 1) * C + (c + 1);
                    if (!(b & (1ULL << tr))) mv.push_back({sq, tr});
                }
            }
        }
    }
    return mv;
}

struct ProofInfo {
    bool ok = false;
    int R = 0, C = 0;
    bool white_wins = false;
    bool start_wt = true;
    uint64_t start_w = 0, start_b = 0;
    size_t nodes_checked = 0;
    size_t strategy_entries = 0;
};

static ProofInfo verify_single(const std::string& path) {
    ProofInfo info;
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        std::cerr << "Cannot open " << path << "\n";
        return info;
    }
    size_t file_size = (size_t)in.tellg();
    in.seekg(0);

    int R = 0, C = 0;
    bool white_wins = false;
    bool start_wt = true;
    uint64_t start_w = 0, start_b = 0;
    bool has_custom_start = false;
    bool got_board = false, got_winner = false;
    size_t strat_count = 0;

    char magic[4] = {};
    in.read(magic, 4);
    bool is_bin = (in.gcount() == 4 && (std::memcmp(magic, "BTPF", 4) == 0 || std::memcmp(magic, "BTP2", 4) == 0));

    // Pre-size flat table so zero resizes happen for binary files!
    size_t est_entries = is_bin ? (file_size / 20) : (file_size / 30);
    size_t init_cap = 1024;
    while (init_cap * 6 < est_entries * 10) init_cap <<= 1; // ~1.67x entries (~0.68 load including loser nodes)
    FlatProofTable table(init_cap);

    if (is_bin) {
        bool is_v2 = (magic[3] == '2');
        uint8_t hdr[4] = {};
        if (!in.read(reinterpret_cast<char*>(hdr), 4)) {
            std::cerr << "FAIL: Truncated header in " << path << "\n";
            return info;
        }
        R = hdr[0];
        C = hdr[1];
        if (!valid_dims(R, C)) {
            std::cerr << "FAIL: Invalid board dimensions " << R << "x" << C << " in " << path << "\n";
            return info;
        }
        if (hdr[2] > 1) {
            std::cerr << "FAIL: Invalid winner byte " << (int)hdr[2] << " in " << path << "\n";
            return info;
        }
        white_wins = (hdr[2] != 0);
        uint64_t all_mask = board_mask(R, C);
        int n = R * C;

        if (is_v2) {
            if (file_size < 24 || (file_size - 24) % 20 != 0) {
                std::cerr << "FAIL: Corrupted/truncated BTP2 file " << path << "\n";
                return info;
            }
            if (hdr[3] > 1) {
                std::cerr << "FAIL: Invalid start_wt byte " << (int)hdr[3] << " in " << path << "\n";
                return info;
            }
            start_wt = (hdr[3] != 0);
            if (!in.read(reinterpret_cast<char*>(&start_w), 8) ||
                !in.read(reinterpret_cast<char*>(&start_b), 8)) {
                std::cerr << "FAIL: Truncated BTP2 start position in " << path << "\n";
                return info;
            }
            if ((start_w & ~all_mask) != 0 || (start_b & ~all_mask) != 0 || (start_w & start_b) != 0) {
                std::cerr << "FAIL: Invalid BTP2 start bitboards in " << path << "\n";
                return info;
            }
            has_custom_start = true;
        } else {
            if (file_size < 8 || (file_size - 8) % 20 != 0) {
                std::cerr << "FAIL: Corrupted/truncated BTPF file " << path << "\n";
                return info;
            }
        }
        got_board = got_winner = true;
        size_t expected_records = (file_size - (is_v2 ? 24 : 8)) / 20;
        size_t read_records = 0;
        std::vector<uint8_t> chunk(20 * 65536);
        while (in) {
            in.read(reinterpret_cast<char*>(chunk.data()), chunk.size());
            if (in.bad()) {
                std::cerr << "FAIL: I/O error reading " << path << "\n";
                return info;
            }
            size_t got = (size_t)in.gcount();
            if (got % 20 != 0) {
                std::cerr << "FAIL: Truncated record in " << path << "\n";
                return info;
            }
            size_t nrec = got / 20;
            for (size_t i = 0; i < nrec; ++i) {
                const uint8_t* buf = chunk.data() + i * 20;
                uint64_t w = 0, b = 0;
                std::memcpy(&w, buf, 8);
                std::memcpy(&b, buf + 8, 8);
                if ((w & ~all_mask) != 0 || (b & ~all_mask) != 0 || (w & b) != 0) {
                    std::cerr << "FAIL: Record #" << (read_records + i) << " has invalid/overlapping bitboards in " << path << "\n";
                    return info;
                }
                if (buf[16] > 1) {
                    std::cerr << "FAIL: Record #" << (read_records + i) << " has invalid turn flag in " << path << "\n";
                    return info;
                }
                bool wt = (buf[16] != 0);
                int frm = buf[17], to = buf[18];
                if (frm < 0 || frm >= n || to < 0 || to >= n) {
                    std::cerr << "FAIL: Record #" << (read_records + i) << " move out of bounds (" << frm << "->" << to << ") in " << path << "\n";
                    return info;
                }
                bool mirrored = false;
                StateKey k = canon(w, b, wt, R, C, mirrored);
                if (mirrored) {
                    frm = mirror_sq(frm, C);
                    to = mirror_sq(to, C);
                }
                table.insert_move(k.w, k.b, k.wt, (uint8_t)frm, (uint8_t)to);
                ++strat_count;
            }
            read_records += nrec;
        }
        if (read_records != expected_records) {
            std::cerr << "FAIL: Record count mismatch in " << path << " (" << read_records << " vs " << expected_records << ")\n";
            return info;
        }
    } else {
        in.clear();
        in.seekg(0);
        std::string line;
        size_t line_no = 0;
        uint64_t all_mask = 0;
        int n = 0;
        while (std::getline(in, line)) {
            ++line_no;
            if (line.empty() || line[0] == '#') continue;
            std::istringstream iss(line);
            std::string tag;
            if (!(iss >> tag)) continue;
            if (tag == "BOARD") {
                if (got_board) {
                    std::cerr << "FAIL: Duplicate BOARD header at line " << line_no << " in " << path << "\n";
                    return info;
                }
                std::string extra;
                if (!(iss >> R >> C) || (iss >> extra) || !valid_dims(R, C)) {
                    std::cerr << "FAIL: Invalid BOARD header at line " << line_no << " in " << path << "\n";
                    return info;
                }
                all_mask = board_mask(R, C);
                n = R * C;
                got_board = true;
            } else if (tag == "WINNER") {
                if (got_winner) {
                    std::cerr << "FAIL: Duplicate WINNER header at line " << line_no << " in " << path << "\n";
                    return info;
                }
                std::string wtok, extra;
                if (!(iss >> wtok) || (iss >> extra) || (wtok != "WHITE" && wtok != "BLACK")) {
                    std::cerr << "FAIL: Invalid WINNER header at line " << line_no << " in " << path << "\n";
                    return info;
                }
                white_wins = (wtok == "WHITE");
                got_winner = true;
            } else if (tag == "W") {
                if (!got_board) {
                    std::cerr << "FAIL: W record before BOARD header at line " << line_no << " in " << path << "\n";
                    return info;
                }
                uint64_t w = 0, b = 0;
                int wt_i = -1, frm = -1, to = -1;
                std::string extra;
                if (!(iss >> std::hex >> w >> b >> std::dec >> wt_i >> frm >> to) || (iss >> extra)) {
                    std::cerr << "FAIL: Malformed W record at line " << line_no << " in " << path << "\n";
                    return info;
                }
                if ((w & ~all_mask) != 0 || (b & ~all_mask) != 0 || (w & b) != 0) {
                    std::cerr << "FAIL: Out-of-board or overlapping pawns at line " << line_no << " in " << path << "\n";
                    return info;
                }
                if ((wt_i != 0 && wt_i != 1) || frm < 0 || frm >= n || to < 0 || to >= n) {
                    std::cerr << "FAIL: Invalid turn or out-of-bounds move at line " << line_no << " in " << path << "\n";
                    return info;
                }
                bool mirrored = false;
                StateKey k = canon(w, b, wt_i != 0, R, C, mirrored);
                if (mirrored) { frm = mirror_sq(frm, C); to = mirror_sq(to, C); }
                table.insert_move(k.w, k.b, k.wt, (uint8_t)frm, (uint8_t)to);
                ++strat_count;
            } else {
                std::cerr << "FAIL: Unknown tag '" << tag << "' at line " << line_no << " in " << path << "\n";
                return info;
            }
        }
        if (in.bad()) {
            std::cerr << "FAIL: I/O error reading " << path << "\n";
            return info;
        }
    }

    if (!got_board || !got_winner) {
        std::cerr << "FAIL: Missing BOARD or WINNER header in " << path << "\n";
        return info;
    }

    uint64_t row_mask = (1ULL << C) - 1ULL;
    uint64_t w_goal = row_mask << ((R - 1) * C);
    uint64_t b_goal = row_mask;
    uint64_t init_w = row_mask | (row_mask << C);
    uint64_t init_b = (row_mask << ((R - 2) * C)) | (row_mask << ((R - 1) * C));
    uint64_t w0 = has_custom_start ? start_w : init_w;
    uint64_t b0 = has_custom_start ? start_b : init_b;
    bool wt0 = has_custom_start ? start_wt : true;
    bool is_standard_initial = (w0 == init_w && b0 == init_b && wt0);

    auto check = [&](auto& self, uint64_t w, uint64_t b, bool wt) -> bool {
        if ((w & b) != 0) { std::cerr << "FAIL: overlapping pawns\n"; return false; }
        if ((w & w_goal) || b == 0) return white_wins;
        if ((b & b_goal) || w == 0) return !white_wins;

        bool dummy = false;
        StateKey k = canon(w, b, wt, R, C, dummy);
        if (table.is_verified(k.w, k.b, k.wt)) return true;

        bool winner_turn = (wt == white_wins);
        auto moves = gen_legal(k.w, k.b, wt, R, C);
        if (moves.empty()) return !winner_turn;

        if (winner_turn) {
            int frm = -1, to = -1;
            if (!table.get_move(k.w, k.b, k.wt, frm, to)) {
                std::cerr << "FAIL: missing strategy entry\n";
                return false;
            }
            bool found = false;
            for (auto& m : moves) {
                if (m.first == frm && m.second == to) { found = true; break; }
            }
            if (!found) {
                std::cerr << "FAIL: illegal strategy move " << frm << "->" << to << "\n";
                return false;
            }
            uint64_t fb = 1ULL << frm, tb = 1ULL << to;
            uint64_t nw = wt ? ((k.w ^ fb) | tb) : (k.w & ~tb);
            uint64_t nb = wt ? (k.b & ~tb) : ((k.b ^ fb) | tb);
            if (!self(self, nw, nb, !wt)) return false;
            table.mark_verified(k.w, k.b, k.wt);
            return true;
        } else {
            for (auto& m : moves) {
                uint64_t fb = 1ULL << m.first, tb = 1ULL << m.second;
                uint64_t nw = wt ? ((k.w ^ fb) | tb) : (k.w & ~tb);
                uint64_t nb = wt ? (k.b & ~tb) : ((k.b ^ fb) | tb);
                if (!self(self, nw, nb, !wt)) return false;
            }
            table.mark_verified(k.w, k.b, k.wt);
            return true;
        }
    };

    bool ok = check(check, w0, b0, wt0);
    info.ok = ok;
    info.R = R; info.C = C;
    info.white_wins = white_wins;
    info.start_wt = wt0;
    info.start_w = w0; info.start_b = b0;
    info.nodes_checked = table.verified_count();
    info.strategy_entries = strat_count;
    if (is_standard_initial) {
        std::printf("C++ VERIFICATION %s: %s | %dx%d (%s wins, root=initial, turn=WHITE) | %zu nodes checked, %zu strategy entries\n",
                    ok ? "PASSED" : "FAILED", path.c_str(), R, C, white_wins ? "WHITE" : "BLACK",
                    info.nodes_checked, info.strategy_entries);
    } else {
        std::printf("C++ VERIFICATION %s: %s | %dx%d (%s wins, root=custom w=0x%llx b=0x%llx, turn=%s) | %zu nodes checked, %zu strategy entries\n",
                    ok ? "PASSED" : "FAILED", path.c_str(), R, C, white_wins ? "WHITE" : "BLACK",
                    (unsigned long long)w0, (unsigned long long)b0, wt0 ? "WHITE" : "BLACK",
                    info.nodes_checked, info.strategy_entries);
    }
    std::fflush(stdout);
    return info;
}

static bool parse_winner_arg(const std::string& s, bool& expect_white) {
    if (s == "WHITE") { expect_white = true; return true; }
    if (s == "BLACK") { expect_white = false; return true; }
    return false;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: verify_proof <proof_file>\n"
                  << "   or: verify_proof --initial <R> <C> <WHITE|BLACK> <file1> [file2 ...]\n"
                  << "   or: verify_proof --suite <R> <C> <WHITE|BLACK> <file1> [file2 ...]\n";
        return 1;
    }

    std::string mode = argv[1];
    if (mode == "--initial") {
        if (argc < 6) {
            std::cerr << "Usage: verify_proof --initial <R> <C> <WHITE|BLACK> <file1> [file2 ...]\n";
            return 1;
        }
        int R = std::atoi(argv[2]);
        int C = std::atoi(argv[3]);
        bool expect_white = false;
        if (!valid_dims(R, C) || !parse_winner_arg(argv[4], expect_white)) {
            std::cerr << "INITIAL FAIL: invalid dimensions or winner token (expected WHITE or BLACK)\n";
            return 1;
        }
        uint64_t row_mask = (1ULL << C) - 1ULL;
        uint64_t init_w = row_mask | (row_mask << C);
        uint64_t init_b = (row_mask << ((R - 2) * C)) | (row_mask << ((R - 1) * C));

        size_t total_nodes = 0, total_strat = 0;
        for (int i = 5; i < argc; ++i) {
            ProofInfo p = verify_single(argv[i]);
            if (!p.ok || p.R != R || p.C != C || p.white_wins != expect_white ||
                !p.start_wt || p.start_w != init_w || p.start_b != init_b) {
                std::cerr << "INITIAL FAIL: " << argv[i] << " is invalid, mismatched, or does not prove the standard initial position (WHITE to move)\n";
                return 1;
            }
            total_nodes += p.nodes_checked;
            total_strat += p.strategy_entries;
        }
        std::printf("================================================================\n");
        std::printf("INITIAL-POSITION VERIFICATION PASSED: Breakthrough %dx%d -> %s WINS! (%d file(s), %zu nodes, %zu strategy entries)\n",
                    R, C, expect_white ? "WHITE (P1)" : "BLACK (P2)", argc - 5, total_nodes, total_strat);
        std::printf("================================================================\n");
        return 0;
    }

    if (mode == "--suite") {
        if (argc < 6) {
            std::cerr << "Usage: verify_proof --suite <R> <C> <WHITE|BLACK> <file1> [file2 ...]\n";
            return 1;
        }
        int R = std::atoi(argv[2]);
        int C = std::atoi(argv[3]);
        bool expect_white = false;
        if (!valid_dims(R, C) || !parse_winner_arg(argv[4], expect_white)) {
            std::cerr << "SUITE FAIL: invalid dimensions or winner token (expected WHITE or BLACK)\n";
            return 1;
        }

        std::unordered_set<StateKey, StateKeyHash> covered_starts;
        size_t total_nodes = 0, total_strat = 0;

        for (int i = 5; i < argc; ++i) {
            ProofInfo p = verify_single(argv[i]);
            if (!p.ok || p.R != R || p.C != C || p.white_wins != expect_white || p.start_wt != false) {
                std::cerr << "SUITE FAIL: sub-proof " << argv[i] << " invalid or mismatched header\n";
                return 1;
            }
            bool dummy = false;
            covered_starts.insert(canon(p.start_w, p.start_b, false, R, C, dummy));
            total_nodes += p.nodes_checked;
            total_strat += p.strategy_entries;
        }

        uint64_t row_mask = (1ULL << C) - 1ULL;
        uint64_t w0 = row_mask | (row_mask << C);
        uint64_t b0 = (row_mask << ((R - 2) * C)) | (row_mask << ((R - 1) * C));
        auto opening_moves = gen_legal(w0, b0, true, R, C);

        int covered_cnt = 0;
        for (auto& m : opening_moves) {
            uint64_t fb = 1ULL << m.first, tb = 1ULL << m.second;
            uint64_t nw = (w0 ^ fb) | tb;
            uint64_t nb = b0 & ~tb;
            bool dummy = false;
            StateKey ck = canon(nw, nb, false, R, C, dummy);
            if (covered_starts.count(ck)) {
                ++covered_cnt;
            } else if (!expect_white) {
                std::cerr << "SUITE FAIL: White opening move " << m.first << "->" << m.second << " NOT covered!\n";
                return 1;
            }
        }
        if (expect_white && covered_cnt == 0) {
            std::cerr << "SUITE FAIL: No winning White opening move covered!\n";
            return 1;
        }
        std::printf("================================================================\n");
        std::printf("SUITE VERIFICATION PASSED: Breakthrough %dx%d -> %s WINS!\n",
                    R, C, expect_white ? "WHITE (P1)" : "BLACK (P2)");
        std::printf("Covered %d/%zu legal White opening moves (%zu unique sub-proofs).\n",
                    covered_cnt, opening_moves.size(), covered_starts.size());
        std::printf("Total verified canonical nodes across sub-proofs: %zu (strategy entries: %zu).\n",
                    total_nodes, total_strat);
        std::printf("================================================================\n");
        return 0;
    }

    if (argc != 2) {
        std::cerr << "Usage: verify_proof <proof_file>\n"
                  << "   or: verify_proof --initial <R> <C> <WHITE|BLACK> <file1> [file2 ...]\n"
                  << "   or: verify_proof --suite <R> <C> <WHITE|BLACK> <file1> [file2 ...]\n";
        return 1;
    }
    ProofInfo p = verify_single(argv[1]);
    return p.ok ? 0 : 1;
}
