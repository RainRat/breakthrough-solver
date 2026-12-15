# Breakthrough Solver

This project finds who wins the board game **Breakthrough** with perfect play and writes a strategy proof file for each solved board. A separate verifier program checks every proof file using only the game rules.

## What Breakthrough Is

Breakthrough is a two-player strategy game invented by Dan Troyka in 2000. White starts with two full rows of pawns at the bottom of a rectangular board, and Black starts with two full rows at the top.

Players take turns moving one pawn one step forward or diagonally forward. Pawns capture only by moving diagonally forward onto an opponent's pawn. The first player who reaches the opposite back row, or captures all opponent pawns, wins. Draws are impossible.

![Breakthrough starting board, legal moves, and goal rows](docs/images/breakthrough-rules.svg)

## Background and Prior Work

Researchers write Breakthrough board dimensions as `width × height` (`columns × rows`). Axis order changes the game completely: on `7×5`, each player starts with 14 pawns, whereas `5×7` starts with 10 pawns per side. Checking both axis orders is critical when comparing results across papers (see Section 2.1 of [De Vink (2022)](https://theses.liacs.nl/pdf/2021-2022-VinkEde.pdf)).

Prior published work solved smaller rectangular boards through 8 columns:

- **J. K. Haugland** solved `3×7` and `5×5` (Black wins; cited in Considine).
- **[Saffidine, Jouandeau, and Cazenave (2011)](https://n.up8.site/pub/2011/solving.pdf)** solved `4×5` and `6×5` (Black wins).
- **[E. de Vink (2022)](https://theses.liacs.nl/pdf/2021-2022-VinkEde.pdf)** solved `4×6` (White wins; Section 2.1 also documents board setup).
- **[Jeffrey Considine (2024, Table 3)](https://open.bu.edu/bitstreams/5163fe14-5364-48f0-8bf5-28266e42e7f9/download#page=10)** compiled and extended solved sizes through `8×4`, adding `3×4`, `3×5`, `4×4`, `5×4`, `6×4`, `7×4`, `8×4` (Black wins) and `3×6`, `3×8`, `4×7`, `4×8`, `5×6` (White wins). Considine's table left `7×5` and `5×7` blank, and `3×H` stopped at `3×8`.
- **[Björnsson et al. (2026)](https://cris.maastrichtuniversity.nl/en/publications/solving-breakthrough-for-the-6x6-board/)** solved `6×6` (White wins; also listed on the [solved-games index](https://github.com/brianhliou/solved-games/blob/main/README.md)).

Searches of published papers, theses, and public code under both board orders found no earlier solution for `7×5`, `3×9`, or `9×4` through `14×4`. These appear to be the first public solutions and proof files for those sizes, though private or unlisted solutions could still exist.

![Solved Breakthrough boards across width and height](docs/images/breakthrough-frontier.svg)

| Board (`cols × rows`) | Squares | Winner | Source |
| :--- | ---: | :--- | :--- |
| `3×4`, `3×5` | 12–15 | Black | Considine (2024, Table 3) |
| `3×6` | 18 | White | Considine (2024, Table 3) |
| `3×7` | 21 | Black | Haugland; Considine (2024, Table 3); confirmed here |
| `3×8` | 24 | White | Considine (2024, Table 3); confirmed here |
| `4×4`, `5×4`, `6×4`, `7×4`, `8×4` | 16–32 | Black | Considine (2024, Table 3); verified here |
| `4×5` | 20 | Black | Saffidine et al. (2011); Considine (2024, Table 3) |
| `4×6` | 24 | White | de Vink (2022); Considine (2024, Table 3) |
| `4×7`, `4×8` | 28–32 | White | Considine (2024, Table 3) |
| `5×5` | 25 | Black | Haugland; Considine (2024, Table 3); verified here |
| `5×6` (`6 rows × 5 cols`) | 30 | White | Considine (2024, Table 3) |
| `6×5` (`5 rows × 6 cols`) | 30 | Black | Saffidine et al. (2011); Considine (2024, Table 3); verified here |
| `6×6` | 36 | White | Björnsson et al. (2026) |
| **`7×5` (`5 rows × 7 cols`)** | **35** | **Black** | **Solved and proof-verified here (10 sub-proofs)** |
| **`3×9` (`9 rows × 3 cols`)** | **27** | **Black** | **Solved and proof-verified here** |
| **`9×4` through `14×4`** | **36–56** | **Black** | **Solved and proof-verified here (6 boards)** |

## Solved Boards

### Main Result: `7×5` Breakthrough

On the **`7×5` board** (`5 rows × 7 cols`), **Black (second player) has a forced win** against all 19 legal opening moves by White.

Up to left-right mirror symmetry, White has 10 distinct opening moves. Against every opening move, Black's winning reply is an immediate diagonal capture. The full strategy spans 10 proof files totaling 438,519,299 moves and 490,201,334 verified positions (8.17 GiB on disk).

Columns are labeled `a` through `g` and rows `1` through `5`.

| Proof File | White Opening Move | Black Winning Reply | Search Time (16 threads) | Verified Positions | Proof Size |
| :--- | :--- | :--- | ---: | ---: | ---: |
| `op0.btpf` | `g2-g3` (`13→20`) | `f4xg3` (`26→20`) | 498.4s | 86,112,449 | 1,472.6 MiB |
| `op1.btpf` | `f2-g3` (`12→20`) | `f4xg3` (`26→20`) | 286.8s | 38,095,921 | 652.5 MiB |
| `op2.btpf` | `f2-f3` (`12→19`) | `e4xf3` (`25→19`) | 219.9s | 43,739,336 | 748.7 MiB |
| `op3.btpf` | `g2-f3` (`13→19`) | `e4xf3` (`25→19`) | 16.1s | 1,842,990 | 31.8 MiB |
| `op4.btpf` | `e2-f3` (`11→19`) | `e4xf3` (`25→19`) | 8.6s | 1,103,547 | 19.0 MiB |
| `op5.btpf` | `e2-e3` (`11→18`) | `d4xe3` (`24→18`) | 4,185.8s | 164,456,804 | 2,797.4 MiB |
| `op6.btpf` | `f2-e3` (`12→18`) | `f4xe3` (`26→18`) | 188.4s | 30,695,697 | 523.7 MiB |
| `op7.btpf` | `d2-e3` (`10→18`) | `d4xe3` (`24→18`) | 294.5s | 37,915,283 | 646.6 MiB |
| `op8.btpf` | `d2-d3` (`10→17`) | `e4xd3` (`25→17`) | 384.3s | 75,967,477 | 1,296.1 MiB |
| `op9.btpf` | `e2-d3` (`11→17`) | `c4xd3` (`23→17`) | 59.0s | 10,271,830 | 175.9 MiB |
| **Total** | **19/19 opening moves** | **All Black wins** | **~102 min** | **490,201,334** | **8,364.3 MiB** |

### Frontier Extensions (`3×9` and `9×4`–`14×4`)

The solver also solved and verified seven rectangular boards: `3×9` continues the alternating wins for 3-column boards (`3×7` Black, `3×8` White, `3×9` Black), and every 4-row board up to `14×4` is a shallow Black win.

| Board (`cols × rows`) | Squares | Winner | Search Time (16 threads) | Verified Positions | Proof Size |
| :--- | ---: | :--- | ---: | ---: | ---: |
| `3×9` (`9 rows × 3 cols`) | 27 | **Black** | 128.47s | 52,097,120 | 754.4 MiB |
| `9×4` (`4 rows × 9 cols`) | 36 | **Black** | 0.020s | 130,300 | 2.3 MiB |
| `10×4` (`4 rows × 10 cols`) | 40 | **Black** | 0.047s | 346,389 | 6.3 MiB |
| `11×4` (`4 rows × 11 cols`) | 44 | **Black** | 0.128s | 883,594 | 16.1 MiB |
| `12×4` (`4 rows × 12 cols`) | 48 | **Black** | 0.245s | 2,109,610 | 38.6 MiB |
| `13×4` (`4 rows × 13 cols`) | 52 | **Black** | 0.592s | 5,471,702 | 100.5 MiB |
| `14×4` (`4 rows × 14 cols`) | 56 | **Black** | 1.763s | 13,157,529 | 242.5 MiB |

## Quick Start

You need `g++` (with C++20 support), `make`, and `python3`.

1. Build the solver and verifier binaries:

   ```bash
   make
   ```

2. Run the smoke test. This command solves the small `4×4` board, checks the proof file with the C++ verifier, and cross-checks the same file with the Python verifier:

   ```bash
   make test
   ```

3. To solve another board and verify its proof file, pass the row count (`--rows`) and column count (`--cols`):

   ```bash
   ./build_bt_par --rows 4 --cols 6 --tt 512 --threads 16 --proof-bin /tmp/bt_4x6.btpf
   ./build_verify --initial 4 6 BLACK /tmp/bt_4x6.btpf
   ```

## Reproducing the Full Proof Files

The compiled `.btpf` proof files are 9.4 GiB in total, and individual files reach 2.8 GiB (`op5.btpf`), so they exceed GitHub's 100 MiB Git file limit and `.gitignore` excludes them.

To verify the saved proof files without running the solver, download and unpack the compressed `v1.0.0` GitHub Release assets (~1.8 GiB compressed, 9.4 GiB unpacked):

```bash
gh release download v1.0.0 --dir .scratch_dl
tar -xzf .scratch_dl/breakthrough-extensions-v1.0.0.tar.gz
mkdir -p proofs/bt_5x7
mv .scratch_dl/op*.btpf.gz proofs/bt_5x7/
gunzip proofs/bt_5x7/op*.btpf.gz
rm -rf .scratch_dl
```

If you prefer to regenerate every proof file from scratch on a fresh clone, run the build and solve scripts. On a 16-core machine, `solve_5x7_suite.sh` takes about 102 minutes and uses up to 8 GiB of RAM; `solve_extensions.sh` takes about 2.5 minutes:

```bash
make
./scripts/solve_5x7_suite.sh
./scripts/solve_extensions.sh
```

Because the solver runs on multiple threads, two runs can pick different valid winning moves. Your new proof files may not match the release SHA-256 checksums, even though they still pass verification.

Once the `.btpf` files are in `proofs/` (either unpacked from `v1.0.0` or solved locally), verify their SHA-256 digests (for release files) and run the C++ verifier:

```bash
make
sha256sum -c proofs/bt_5x7/SHA256SUMS
./build_verify --suite 5 7 BLACK proofs/bt_5x7/op*.btpf

sha256sum -c proofs/extensions/SHA256SUMS
./build_verify --initial 9 3 BLACK proofs/extensions/bt_9x3.btpf
for c in 9 10 11 12 13 14; do
    ./build_verify --initial 4 "$c" BLACK "proofs/extensions/bt_4x${c}.btpf"
done
```

## Where to Look Next

- [docs/development.md](docs/development.md): Bitboard representation, search algorithm, `BTP2` file layout, verifier design, and CLI flags.
- [docs/images/](docs/images/): Board rules diagram and solved-boards chart.
- [src/](src/): Solver and C++ verifier source files (`breakthrough.hpp`, `bt_parallel.cpp`, `bt_solver.cpp`, `verify_proof.cpp`).
- [scripts/](scripts/): Python verifier (`verify_proof.py`), opening-book extractor (`extract_opening_book.py`), and solve scripts.
- [proofs/bt_5x7/SHA256SUMS](proofs/bt_5x7/SHA256SUMS) and [proofs/extensions/SHA256SUMS](proofs/extensions/SHA256SUMS): SHA-256 checksums for archived proof files.
