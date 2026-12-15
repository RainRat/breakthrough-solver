#!/usr/bin/env bash
set -euo pipefail

mkdir -p proofs/bt_5x7

echo "=== Solving & Verifying all 10 symmetry-unique White openings for 5 rows x 7 cols Breakthrough ==="
for k in $(seq 0 9); do
    out="proofs/bt_5x7/op${k}.btpf"
    if [ -f "$out" ]; then
        if ./build_verify "$out" >/dev/null 2>&1; then
            echo "--- Skipping op${k} (existing proof verified) ---"
            continue
        fi
        echo "--- Re-solving op${k} (existing file failed verification) ---"
    else
        echo "--- Solving opening ${k}/10 ---"
    fi
    ./build_bt_par --rows 5 --cols 7 --tt 4096 --threads 16 --opening-idx "$k" --proof-bin "$out"
    ./build_verify "$out"
done

echo "=== Running Full Suite Verification (all 19 legal White opening moves) ==="
./build_verify --suite 5 7 BLACK proofs/bt_5x7/op*.btpf
