#!/usr/bin/env python3
"""
Independent, zero-trust verifier for Breakthrough proof DAGs.
Uses ONLY the raw rules of Breakthrough (no race patterns, no heuristics).
"""
import os
import struct
import sys

def mirror_board(x: int, R: int, C: int) -> int:
    row_mask = (1 << C) - 1
    res = 0
    for r in range(R):
        row = (x >> (r * C)) & row_mask
        rev = 0
        for c in range(C):
            if row & (1 << c):
                rev |= 1 << (C - 1 - c)
        res |= rev << (r * C)
    return res

def canonicalize(w: int, b: int, R: int, C: int):
    mw = mirror_board(w, R, C)
    if mw < w:
        return (mw, mirror_board(b, R, C), True)
    if mw > w:
        return (w, b, False)
    mb = mirror_board(b, R, C)
    if mb < b:
        return (mw, mb, True)
    return (w, b, False)

def legal_moves(w: int, b: int, w_turn: bool, R: int, C: int):
    moves = []
    occ = w | b
    if w_turn:
        for r in range(R - 1):
            for c in range(C):
                sq = r * C + c
                if not (w & (1 << sq)):
                    continue
                # Straight forward: empty only
                to_f = (r + 1) * C + c
                if not (occ & (1 << to_f)):
                    moves.append((sq, to_f))
                # Diagonal left: empty or capture Black
                if c > 0:
                    to_l = (r + 1) * C + (c - 1)
                    if not (w & (1 << to_l)):
                        moves.append((sq, to_l))
                # Diagonal right: empty or capture Black
                if c + 1 < C:
                    to_r = (r + 1) * C + (c + 1)
                    if not (w & (1 << to_r)):
                        moves.append((sq, to_r))
    else:
        for r in range(1, R):
            for c in range(C):
                sq = r * C + c
                if not (b & (1 << sq)):
                    continue
                to_f = (r - 1) * C + c
                if not (occ & (1 << to_f)):
                    moves.append((sq, to_f))
                if c > 0:
                    to_l = (r - 1) * C + (c - 1)
                    if not (b & (1 << to_l)):
                        moves.append((sq, to_l))
                if c + 1 < C:
                    to_r = (r - 1) * C + (c + 1)
                    if not (b & (1 << to_r)):
                        moves.append((sq, to_r))
    return moves

def apply_move(w: int, b: int, w_turn: bool, frm: int, to: int):
    fbit = 1 << frm
    tbit = 1 << to
    if w_turn:
        return ((w ^ fbit) | tbit, b & ~tbit)
    else:
        return (w & ~tbit, (b ^ fbit) | tbit)

def mirror_sq(sq: int, C: int) -> int:
    r, c = divmod(sq, C)
    return r * C + (C - 1 - c)

def valid_dims(R: int, C: int) -> bool:
    return R >= 4 and C >= 3 and R * C <= 64

def verify(path: str) -> bool:
    R = C = None
    white_wins = None
    start_wt = True
    start_w = start_b = None
    # Map canonical (cw, cb, w_turn) -> (orig_from, orig_to) in canonical orientation
    strategy = {}

    with open(path, "rb") as fb:
        magic = fb.read(4)

    if magic in (b"BTPF", b"BTP2"):
        is_v2 = (magic == b"BTP2")
        hdr_size = 24 if is_v2 else 8
        file_size = os.path.getsize(path)
        if file_size < hdr_size or (file_size - hdr_size) % 20 != 0:
            print(f"FAIL: Corrupted/truncated binary proof file {path}")
            return False
        with open(path, "rb") as fb:
            if is_v2:
                _, R, C, ww, swt, start_w, start_b = struct.unpack("<4sBBBBQQ", fb.read(24))
                if not valid_dims(R, C):
                    print(f"FAIL: Invalid dimensions {R}x{C} in {path}")
                    return False
                if ww not in (0, 1) or swt not in (0, 1):
                    print(f"FAIL: Invalid header flags in {path}")
                    return False
                all_mask = (1 << (R * C)) - 1
                if (start_w & ~all_mask) or (start_b & ~all_mask) or (start_w & start_b):
                    print(f"FAIL: Invalid start bitboards in {path}")
                    return False
                white_wins = bool(ww)
                start_wt = bool(swt)
            else:
                _, R, C, ww, _ = struct.unpack("<4sBBBB", fb.read(8))
                if not valid_dims(R, C):
                    print(f"FAIL: Invalid dimensions {R}x{C} in {path}")
                    return False
                if ww not in (0, 1):
                    print(f"FAIL: Invalid winner byte in {path}")
                    return False
                all_mask = (1 << (R * C)) - 1
                white_wins = bool(ww)
            data = fb.read()
        n = R * C
        for idx, off in enumerate(range(0, len(data), 20)):
            w, b, wt_i, frm, to, _ = struct.unpack_from("<QQBBBB", data, off)
            if (w & ~all_mask) or (b & ~all_mask) or (w & b):
                print(f"FAIL: Record #{idx} has invalid or overlapping bitboards in {path}")
                return False
            if wt_i not in (0, 1) or frm >= n or to >= n:
                print(f"FAIL: Record #{idx} has invalid turn or out-of-bounds move in {path}")
                return False
            wt = bool(wt_i)
            cw, cb, mirrored = canonicalize(w, b, R, C)
            if mirrored:
                frm = mirror_sq(frm, C)
                to = mirror_sq(to, C)
            strategy[(cw, cb, wt)] = (frm, to)
    else:
        all_mask = 0
        n = 0
        try:
            with open(path, "r") as f:
                for line_no, raw_line in enumerate(f, 1):
                    line = raw_line.strip()
                    if not line or line.startswith("#"):
                        continue
                    parts = line.split()
                    tag = parts[0]
                    if tag == "BOARD":
                        if R is not None or len(parts) != 3:
                            print(f"FAIL: Invalid or duplicate BOARD header at line {line_no} in {path}")
                            return False
                        R, C = int(parts[1]), int(parts[2])
                        if not valid_dims(R, C):
                            print(f"FAIL: Invalid dimensions {R}x{C} at line {line_no} in {path}")
                            return False
                        n = R * C
                        all_mask = (1 << n) - 1
                    elif tag == "WINNER":
                        if white_wins is not None or len(parts) != 2 or parts[1] not in ("WHITE", "BLACK"):
                            print(f"FAIL: Invalid or duplicate WINNER header at line {line_no} in {path}")
                            return False
                        white_wins = (parts[1] == "WHITE")
                    elif tag == "W":
                        if R is None:
                            print(f"FAIL: W record before BOARD header at line {line_no} in {path}")
                            return False
                        if len(parts) != 6:
                            print(f"FAIL: Malformed W record at line {line_no} in {path}")
                            return False
                        w = int(parts[1], 16)
                        b = int(parts[2], 16)
                        wt_i = int(parts[3])
                        frm = int(parts[4])
                        to = int(parts[5])
                        if w < 0 or b < 0 or (w & ~all_mask) or (b & ~all_mask) or (w & b):
                            print(f"FAIL: Out-of-board or overlapping bitboards at line {line_no} in {path}")
                            return False
                        if wt_i not in (0, 1) or frm < 0 or frm >= n or to < 0 or to >= n:
                            print(f"FAIL: Invalid turn or out-of-bounds move at line {line_no} in {path}")
                            return False
                        wt = bool(wt_i)
                        cw, cb, mirrored = canonicalize(w, b, R, C)
                        if mirrored:
                            frm = mirror_sq(frm, C)
                            to = mirror_sq(to, C)
                        strategy[(cw, cb, wt)] = (frm, to)
                    else:
                        print(f"FAIL: Unknown tag {tag!r} at line {line_no} in {path}")
                        return False
        except ValueError as e:
            print(f"FAIL: Parse error in {path}: {e}")
            return False

    if R is None or C is None or white_wins is None:
        print(f"FAIL: Missing BOARD or WINNER header in {path}")
        return False

    row_mask = (1 << C) - 1
    w_goal = row_mask << ((R - 1) * C)
    b_goal = row_mask
    init_w = row_mask | (row_mask << C)
    init_b = (row_mask << ((R - 2) * C)) | (row_mask << ((R - 1) * C))
    w0 = start_w if start_w is not None else init_w
    b0 = start_b if start_b is not None else init_b
    wt0 = start_wt
    root_label = "root=initial, turn=WHITE" if (w0 == init_w and b0 == init_b and wt0) else f"root=custom w={hex(w0)} b={hex(b0)}, turn={'WHITE' if wt0 else 'BLACK'}"

    verified = set()
    sys.setrecursionlimit(max(20000, sys.getrecursionlimit()))

    def check(w: int, b: int, wt: bool) -> bool:
        if (w & b) != 0:
            print("FAIL: Overlapping pawns!")
            return False
        if (w & w_goal) or b == 0:
            return white_wins
        if (b & b_goal) or w == 0:
            return not white_wins

        cw, cb, _ = canonicalize(w, b, R, C)
        key = (cw, cb, wt)
        if key in verified:
            return True

        winner_turn = (wt == white_wins)
        moves = legal_moves(cw, cb, wt, R, C)
        if not moves:
            # No legal moves (shouldn't happen before goal/capture)
            return not winner_turn

        if winner_turn:
            if key not in strategy:
                print(f"FAIL: Missing strategy entry for winner node {hex(cw)} {hex(cb)} wt={wt}")
                return False
            frm, to = strategy[key]
            if (frm, to) not in moves:
                print(f"FAIL: Illegal move ({frm}->{to}) at {hex(cw)} {hex(cb)} wt={wt}")
                return False
            nw, nb = apply_move(cw, cb, wt, frm, to)
            if not check(nw, nb, not wt):
                return False
            verified.add(key)
            return True
        else:
            # Loser to move: EVERY legal move must lead to a verified win for winner!
            for frm, to in moves:
                nw, nb = apply_move(cw, cb, wt, frm, to)
                if not check(nw, nb, not wt):
                    return False
            verified.add(key)
            return True

    ok = check(w0, b0, wt0)
    print(f"VERIFICATION {'PASSED' if ok else 'FAILED'}: {R}x{C} ({'WHITE' if white_wins else 'BLACK'} wins, {root_label}), "
          f"{len(verified)} canonical nodes checked, {len(strategy)} strategy entries.")
    return ok

if __name__ == "__main__":
    if len(sys.argv) != 2:
        print("Usage: verify_proof.py <proof_file>")
        sys.exit(1)
    sys.exit(0 if verify(sys.argv[1]) else 1)
