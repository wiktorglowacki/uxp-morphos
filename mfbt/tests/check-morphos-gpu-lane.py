#!/usr/bin/env python3
"""Who decides the Skia GPU lane: the user pref, or the tester's env var?

The rule is MorphOSGPULaneRequested() in mfbt/MorphOSCompat.c; its two inputs
are the bool pref morphos.gpu.acceleration (on by default, shipped in
modules/libpref/init/all.js) and MOZ_MORPHOS_SKIA_GPU ("1" on, "0" off, else
defer to the pref). The functions are extracted from the shipped sources by
name, so this checks the code the browser runs rather than a copy of it.

What this cannot test: whether a GPU is actually used. WindowGPU's admission
self-tests (widget/morphos/tests/test_window_gpu.py) own that, and a machine
that asks for the lane but has no R300-R500 renderer still paints in software.
"""

import subprocess
import sys
import tempfile
from pathlib import Path

here = Path(__file__).resolve().parent
source = Path(sys.argv[1]) if len(sys.argv) > 1 else here.parent / "MorphOSCompat.c"
alljs = here.parents[1] / "modules/libpref/init/all.js"
text = source.read_text()


def body(signature):
    start = text.index(signature)
    end = text.index("\n}\n", start) + 3
    return text[start:end]


program = (
    "#include <stdio.h>\n#include <string.h>\n"
    + body("int\nMorphOSEnvValueIsOne(")
    + body("int\nMorphOSEnvValueIsZero(")
    + body("int\nMorphOSGPULaneRequested(")
    + r"""
struct row { int pref; const char* env; int expected; };
/* One row per decision the shipped build can make; "1\n" and "0\n" are what
 * libnix's getenv() returns for an ENV: variable. */
static struct row rows[] = {
  { 1, NULL, 1 },          /* fresh profile, no env: on */
  { 0, NULL, 0 },          /* user unchecked it: off */
  { 1, "", 1 },            /* SetEnv NAME "" leaves the pref in charge */
  { 1, "0", 0 },           /* tester forces off */
  { 1, "0\n", 0 },         /* ENV: line terminator, as getenv() returns it */
  { 1, "0 ", 0 },
  { 0, "1", 1 },           /* tester forces on over an unchecked pref */
  { 0, "1\n", 1 },
  { 1, "1", 1 },
  { 1, "10", 1 },          /* only "1" is one */
  { 0, "10", 0 },
  { 1, "yes", 1 },
  { 0, "yes", 0 },
  { 1, " 1", 1 },          /* " 1" is not one, so the pref answers */
  { 0, " 1", 0 },
};
int main(void) {
  size_t i;
  int failures = 0;
  for (i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
    int actual = MorphOSGPULaneRequested(rows[i].pref, rows[i].env);
    if (actual != rows[i].expected) {
      printf("pref=%d env=%s: expected %d, got %d\n", rows[i].pref,
             rows[i].env ? rows[i].env : "(unset)", rows[i].expected, actual);
      ++failures;
    }
  }
  printf("%lu pref/env combinations, %d failures\n",
         (unsigned long)(sizeof(rows) / sizeof(rows[0])), failures);
  return failures != 0;
}
"""
)

with tempfile.TemporaryDirectory(prefix="gpu-lane-") as scratch:
    path = Path(scratch) / "lane.c"
    path.write_text(program)
    binary = Path(scratch) / "lane"
    build = subprocess.run(
        ["cc", "-std=c99", "-Wall", "-Werror", "-o", str(binary), str(path)],
        capture_output=True,
        text=True,
    )
    if build.returncode:
        sys.exit("gpu-lane rule did not build:\n" + build.stderr)
    run = subprocess.run([str(binary)], capture_output=True, text=True)
sys.stdout.write(run.stdout)
if run.returncode:
    sys.exit("gpu-lane rule check FAILED")

# The pref has to be on in the shipped defaults, not merely absent: a profile
# defaults file that never mentions it would leave gfxPlatform's own default in
# charge, and a typo in the name would repeat that silently.
lines = [line.strip() for line in alljs.read_text().splitlines()]
matches = [line for line in lines if line.startswith('pref("morphos.gpu.acceleration"')]
if matches != ['pref("morphos.gpu.acceleration", true);']:
    sys.exit(
        "all.js must ship morphos.gpu.acceleration as true exactly once, got %r"
        % matches
    )

# And the switch has exactly one reader, so no second site can disagree.
readers = sorted(
    str(p.relative_to(here.parents[1]))
    for p in here.parents[1].rglob("*.cpp")
    if "MOZ_MORPHOS_SKIA_GPU" in p.read_text(errors="replace")
)
if readers != ["gfx/thebes/gfxPlatformMorphOS.cpp"]:
    sys.exit(
        "MOZ_MORPHOS_SKIA_GPU must be read only in gfxPlatformMorphOS.cpp, found %r"
        % readers
    )

print("PASS default on, env 0 off, env 1 on, pref decides otherwise")
