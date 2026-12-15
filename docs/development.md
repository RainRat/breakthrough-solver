# Developer Notes

This document describes how the Breakthrough solver and proof verifiers work under the hood.

## Board Representation

Both players fit in two `uint64_t` bitboards in [src/breakthrough.hpp](../src/breakthrough.hpp). Square `sq = r * C + c` maps row `r` (`0` is White's back rank, `R - 1` is Black's back rank) and column `c` (`0..C-1`) to bit `1ULL << sq`. Supported boards satisfy `R >= 4`, `C >= 3`, and `R * C <= 64` (up to 64 squares).

Because Breakthrough is symmetric left to right, `BoardSpec::canonicalize` mirrors both bitboards horizontally and keeps the lexicographically smaller `(w, b)` pair. All transposition table lookups, proof exports, and verifier checks operate on canonical positions.

## Search Engine

[src/bt_parallel.cpp](../src/bt_parallel.cpp) runs parallel Depth-First Proof-Number Search (`df-pn`) across shared threads:

- **Threshold inflation:** Nodes use `1 + epsilon` inflation (`epsilon = 0.25`) to reduce re-expansions across sibling branches. Root `mid()` calls return exact `(phi, delta)` pairs directly so transposition table evictions cannot cause search ping-pong.
- **Exact endgame shortcuts:** `eval_terminal` resolves 1-ply penultimate-rank wins, forced penultimate-rank capture pruning, 3-ply unstoppable threats (`has_3ply_win`), and turn-dependent uncontested race cones (`w_cone_move` and `w_cone_wait`).
- **Move ordering:** Captures come before quiet moves, and moves closer to the goal rank come first.
- **Shared transposition table:** Each `TTBucket` holds 4 32-byte `TTEntry` slots (128 bytes per bucket), guarded by 16,384 cache-line-padded spinlock stripes (`StripedTT`). The table rounds bucket counts down to a power of 2. For example, `--tt 6144` allocates `2^25` buckets (`4,096 MiB`), which equals `--tt 4096`. The solver prints both `tt_req` and `tt_alloc` at startup.
- **Thread diversification:** Threads add virtual loss to in-flight children using a 65,536-slot atomic counter table (`inflight_`).

## Proof Export (`BTP2` Format)

When `--proof-bin` is given, the solver expands every solved terminal shortcut (1-ply, 3-ply, and race cones) back into explicit single moves so the proof file contains no domain assumptions. Exports write to `<path>.tmp`, call `flush()` and `close()`, check stream state, and rename atomically to `<path>`.

Binary layout (little-endian):

- **Header (24 bytes):**
  - `4B`: magic `"BTP2"`
  - `1B`: rows `R`
  - `1B`: columns `C`
  - `1B`: `white_wins` (`1` for White win, `0` for Black win)
  - `1B`: `start_wt` (`1` if White moves first at start, `0` if Black moves first)
  - `8B`: `uint64_t start_w` bitboard
  - `8B`: `uint64_t start_b` bitboard
- **Records (20 bytes each):**
  - `8B`: `uint64_t w` bitboard
  - `8B`: `uint64_t b` bitboard
  - `1B`: `wt` (`1` for White turn, `0` for Black turn)
  - `1B`: `from` square (`0..R*C-1`)
  - `1B`: `to` square (`0..R*C-1`)
  - `1B`: padding (`0`)

## Independent Verifiers

The C++ verifier ([src/verify_proof.cpp](../src/verify_proof.cpp)) and Python verifier ([scripts/verify_proof.py](../scripts/verify_proof.py)) share no headers or code with the solver. Both validate dimensions, header flags, bitboard masks (`w & ~all_mask == 0`, `b & ~all_mask == 0`, `(w & b) == 0`), turn flags, and move square bounds before applying left-right mirroring.

`build_verify` stores states and verified flags in a flat 20-byte-per-slot open-addressed table (`FlatProofTable`). Peak memory is 5.00 GiB RSS on the 164.5M-node `op5.btpf` proof file.

At winner nodes, the verifier checks that one legal move matches the recorded strategy entry and recurses into that child. At loser nodes, the verifier recurses into every legal move. Every branch must terminate in a proven win for the declared winner.

- `--initial <R> <C> <WHITE|BLACK> <files...>`: Verifies that each proof file starts from the standard starting position with White to move.
- `--suite <R> <C> <WHITE|BLACK> <files...>`: Verifies multiple sub-proofs and checks that they cover all legal first moves by White (under mirror symmetry).

## CLI Options and Exit Codes

### `build_bt_par`

```text
./build_bt_par --rows <R> --cols <C> [--tt <MB>] [--threads <N>]
               [--max-nodes <N>] [--opening-idx <k>]
               [--proof <text_path>] [--proof-bin <bin_path>]
```

- Exit `0`: Solved (and proof file exported if requested).
- Exit `1`: Unsupported board size.
- Exit `2`: Proof export failed.
- Exit `3`: `--opening-idx` out of range.
- Exit `4`: Node budget `--max-nodes` reached without solving (`UNRESOLVED`). Existing proof files are left untouched.

### `build_verify`

```text
./build_verify <proof_file>
./build_verify --initial <R> <C> <WHITE|BLACK> <file1> [file2 ...]
./build_verify --suite <R> <C> <WHITE|BLACK> <file1> [file2 ...]
```

Returns `0` when verification passes and `1` on any malformed file, missing branch, or root mismatch.
