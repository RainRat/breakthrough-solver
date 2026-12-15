#!/usr/bin/env bash
set -euo pipefail

mkdir -p proofs/extensions

CASES=(
    "9 3 BLACK proofs/extensions/bt_9x3.btpf"
    "4 9 BLACK proofs/extensions/bt_4x9.btpf"
    "4 10 BLACK proofs/extensions/bt_4x10.btpf"
    "4 11 BLACK proofs/extensions/bt_4x11.btpf"
    "4 12 BLACK proofs/extensions/bt_4x12.btpf"
    "4 13 BLACK proofs/extensions/bt_4x13.btpf"
    "4 14 BLACK proofs/extensions/bt_4x14.btpf"
)

echo "=== Solving & Verifying Breakthrough Extensions (3x9 and 9x4..14x4) ==="
for entry in "${CASES[@]}"; do
    read -r R C W out <<< "$entry"
    if [ -f "$out" ]; then
        if ./build_verify --initial "$R" "$C" "$W" "$out" >/dev/null 2>&1; then
            echo "--- Skipping ${R}x${C} (existing initial-position proof verified) ---"
            continue
        fi
        echo "--- Re-solving ${R}x${C} (existing file failed verification) ---"
    else
        echo "--- Solving ${R}x${C} -> $out ---"
    fi
    ./build_bt_par --rows "$R" --cols "$C" --tt 4096 --threads 16 --proof-bin "$out"
    ./build_verify --initial "$R" "$C" "$W" "$out"
done

echo "=== All 7 Breakthrough Extension Initial-Position Proofs Verified ==="
