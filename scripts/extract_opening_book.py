#!/usr/bin/env python3
"""Extract Black's exact optimal first reply from each BTP2 opening proof file."""
import glob, struct, sys

def sq_name(sq: int, C: int) -> str:
    r, c = divmod(sq, C)
    return f"{chr(ord('a') + c)}{r + 1}"

def main():
    files = sorted(glob.glob("proofs/bt_5x7/op*.btpf"))
    print("| Opening | White Move | Black Winning Reply | Strategy Entries | Proof File Size |")
    print("| :--- | :--- | :--- | ---: | ---: |")
    for path in files:
        with open(path, "rb") as f:
            hdr = f.read(24)
            magic, R, C, ww, swt, sw, sb = struct.unpack("<4sBBBBQQ", hdr)
            assert magic == b"BTP2"
            # Determine White's opening move by XOR with initial white
            row_mask = (1 << C) - 1
            w0 = row_mask | (row_mask << C)
            diff = w0 ^ sw
            w_from = (w0 & diff).bit_length() - 1
            w_to = (sw & diff).bit_length() - 1
            # First record in BTP2 is the root (start_w, start_b, start_wt)
            rec = f.read(20)
            rw, rb, rwt, b_from, b_to, _ = struct.unpack("<QQBBBB", rec)
            assert rw == sw and rb == sb and rwt == 0
            f.seek(0, 2)
            sz = f.tell()
            n_entries = (sz - 24) // 20
            op_name = path.split("/")[-1].replace(".btpf", "")
            print(f"| `{op_name}` | `{sq_name(w_from, C)}-{sq_name(w_to, C)}` ({w_from}→{w_to}) | "
                  f"`{sq_name(b_from, C)}-{sq_name(b_to, C)}` ({b_from}→{b_to}) | {n_entries:,} | {sz / (1024*1024):.1f} MB |")

if __name__ == "__main__":
    main()
