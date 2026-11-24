// PowerFox: exercises the char16_t word-at-a-time equality leaf
// (morphos_eq16, mfbt/morphoscompat/Char16Asm.S, reached through
// mozilla::PodEqualChars16) from js::EqualChars and HasSubstringAt.
//
// Both operands come from separate String.fromCharCode calls, so they are
// distinct objects with two-byte storage: an equal pointer would short-circuit
// before EqualChars, and latin1 storage would take the other branch.  Lengths
// straddle the leaf's entry threshold (8 units) and the parse-time class the
// old 128-unit `memcmp` cut used to cover, plus both tails (odd unit count,
// fewer than four words left).

function ck(cond, msg) {
  if (!cond)
    throw new Error("FAIL: " + msg);
}

function mk(len, tweakAt, tweak) {
  var units = new Array(len);
  // Distinct per index, so a 17-unit window occurs exactly once and a flipped
  // unit can never be masked by a repeating pattern.  Unit 0 is outside
  // Latin-1, which forces two-byte storage for the whole string.
  for (var i = 0; i < len; i++)
    units[i] = i === 0 ? 0x1234 : 0x100 + i;
  if (tweakAt >= 0)
    units[tweakAt] ^= tweak;
  return String.fromCharCode.apply(null, units);
}

var lens = [];
for (var n = 1; n <= 200; n++)
  lens.push(n);
lens.push(255, 256, 257, 511, 512, 513);
// The class that used to leave the leaf for libnix memcmp: a tail bug here only
// shows above 128 units, and 4096 is four KiB of string in one compare.
lens.push(1024, 2048, 4096);

for (var i = 0; i < lens.length; i++) {
  var len = lens[i];
  var a = mk(len, -1, 0);
  // Each call builds its own JSString, so EqualChars runs on two distinct
  // headers rather than short-circuiting.  (String primitives compare by
  // value, so JS cannot assert that here; do not add an identity check.)
  var b = mk(len, -1, 0);

  ck(a == b, "equal two-byte strings at len " + len);

  // One flipped code unit must be found, including the last word and the
  // odd trailing unit, whichever of those the length ends on.
  var step = len > 16 ? Math.floor(len / 8) : 1;
  for (var k = 0; k < len; k += step) {
    var c = mk(len, k, 1);
    ck(a != c, "mismatch at " + k + " of " + len);
  }
  var last = mk(len, len - 1, 1);
  ck(a != last, "mismatch at the last unit of " + len);
}

// HasSubstringAt: a two-byte pattern whose characters start at an odd unit
// index, i.e. 2 mod 4, so the leaf's lead-in path runs; and an equal copy at
// the other parity, which forces the scalar fallback.
var text = mk(200, -1, 0);
var pat = text.substring(29, 46);
ck(pat.length === 17, "pattern length");
ck(text.startsWith(pat, 29), "startsWith, both sides 2 mod 4");
ck(text.endsWith(pat, 46), "endsWith, both sides 2 mod 4");
ck(!text.startsWith(pat, 30), "startsWith, shifted content must differ");

var base = mk(64, -1, 0);
var shifted = ("X" + base).substring(1);
ck(base == shifted, "shifted copy is equal");
ck(base.startsWith(shifted), "equal, 0 vs 2 mod 4 (scalar path)");
ck(shifted.startsWith(base), "equal, 2 vs 0 mod 4 (scalar path)");
ck(base.startsWith(shifted, 1) === false, "shifted start must differ");

print("char16 equality leaf: PASS");
