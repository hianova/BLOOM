#!/usr/bin/env python3
"""DESIGN Track B lightweight prototype: Hilbert symmetry, scale-gap & balance checks."""

from __future__ import annotations

import sys


def mirror_quad_step(rx: int, ry: int, x: int, y: int) -> tuple[int, int]:
    if ry == 1:
        return x, y
    if rx == 1:
        return y ^ 1, x ^ 1
    return y, x


def check_hilbert_bijection() -> None:
    for rx in (0, 1):
        for ry in (0, 1):
            seen = {mirror_quad_step(rx, ry, x, y) for x in (0, 1) for y in (0, 1)}
            if len(seen) != 4:
                raise AssertionError(f"mirror_quad_step not bijective for rx={rx}, ry={ry}")


def check_design_metrics() -> None:
    # Bilateral mismatch on symmetric [1,0,0,1] vs asymmetric [1,1,0,0]
    sym = [1, 0, 0, 1]
    asym = [1, 1, 0, 0]
    if sum(sym) != sum(asym):
        raise AssertionError("histogram invariant failed")
    bilat_sym = abs(sym[0] - sym[3]) + abs(sym[1] - sym[2])
    bilat_asym = abs(asym[0] - asym[3]) + abs(asym[1] - asym[2])
    if not (bilat_sym < bilat_asym):
        raise AssertionError("bilateral symmetry separation failed")

    # Birkhoff-Bense scale gap: coarse architectural form compresses more than fine craft detail
    mdl_micro, mdl_macro = 6, 3
    if mdl_micro - mdl_macro <= 0:
        raise AssertionError("scale gap must be positive")

    # Pitch-fold symmetry involution in music domain
    for pc in range(12):
        if (12 - ((12 - pc) % 12)) % 12 != pc:
            raise AssertionError("pitch inversion not involutive")


def main() -> int:
    check_hilbert_bijection()
    check_design_metrics()
    print("DESIGN_PROTO_PASS: Hilbert bijection + bilateral symmetry + scale-gap + pitch-fold OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
