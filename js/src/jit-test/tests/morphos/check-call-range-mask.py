#!/usr/bin/env python3
"""Check the absolute-call range guard against the encoding it guards.

A `bla` with AA=1 carries a 26-bit *sign-extended* displacement, so the
reachable absolute range is 0..0x01fffffc, not 0..0x03fffffc: the guard must
reject 0x02000000..0xffffffff.  JOffImm26::encode() masks to 24 bits and
would send a target of 0x02000000 to 0 without a word of complaint in a
release build, which is what the guard has to prevent.
"""

import random
import re
import sys
from pathlib import Path

backend = (
    Path(sys.argv[1])
    if len(sys.argv) > 1
    else (Path(__file__).resolve().parents[3] / "jit/osxppc")
)
sources = sorted(path for path in backend.glob("*.cpp"))
guards = {}
for path in sources:
    for number, line in enumerate(path.read_text().splitlines(), 1):
        for match in re.finditer(r"\(uint32_t\)[\w.]+ & (0x[0-9a-fA-F]+)", line):
            mask = int(match.group(1), 16)
            guards.setdefault(mask, []).append(f"{path.name}:{number}")

encode_mask = re.search(
    r"class JOffImm26.*?encode\(\)\s*\{.*?& (0x[0-9a-fA-F]+);",
    (backend / "Assembler-ppc.h").read_text(),
    re.S,
)
assert encode_mask, "JOffImm26::encode() mask not found"
encode = int(encode_mask.group(1), 16)
assert encode == 0x03FFFFFC, hex(encode)

# Bit 25 of the byte displacement is the sign: 0..(2**25 - 1) is the
# reachable word-aligned window, and no address with a bit above it set can be
# encoded as a positive displacement.
reach_max = (1 << 25) - 4
guard = (~((1 << 25) - 1)) & 0xFFFFFFFF
assert guard == 0xFE000000, hex(guard)
assert guards, f"no absolute-call range guard left in {backend}"
assert set(guards) == {guard}, {hex(mask): sites for mask, sites in guards.items()}

addresses = [
    0,
    4,
    0x01000000,
    reach_max - 4,
    reach_max,
    0x02000000,
    0x03FFFFFC,
    0x04000000,
    0x10000000,
    0x4D700000,
    0x7FFFFFFC,
    0x80000000,
    0xFFFFFFFC,
]
addresses += [random.randrange(0, 1 << 32) & ~3 for _ in range(10000)]
for address in addresses:
    encoded = address & encode
    rebuilt = encoded - (1 << 26) if encoded & (1 << 25) else encoded
    if address & guard:
        assert rebuilt != address, hex(address)
    else:
        assert rebuilt == address, hex(address)

# The mask this replaced accepted 0x02000000..0x03fffffc, which re-encode as
# negative displacements: the failure the guard exists to catch.
for address in (0x02000000, 0x03FFFFFC):
    assert not address & 0xFC000000
    encoded = address & encode
    assert encoded - (1 << 26) != address
print(
    f"call-range host check PASS: guard {guard:#010x} at "
    f"{sum(len(sites) for sites in guards.values())} sites, "
    f"reach 0..{reach_max:#x}, {len(addresses)} addresses round-trip"
)
