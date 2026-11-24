#!/usr/bin/env python3
"""Run the shipped MorphOSEnvValueIsOne() over the values libnix can return.

An ENV: variable is a text file whose lines end with '\\n', and getenv() with
GVF_BINARY_VAR returns that terminator as part of the value: "1\n" is the
value a user gets from `SetEnv MOZ_MORPHOS_SKIA_GPU 1`, and it has to mean on.
"""

import subprocess
import sys
import tempfile
from pathlib import Path

here = Path(__file__).resolve().parent
source = Path(sys.argv[1]) if len(sys.argv) > 1 else here.parent / "MorphOSCompat.c"
text = source.read_text()
start = text.index("int\nMorphOSEnvValueIsOne(")
function = text[start : text.index("\n}\n", start) + 3]

on = ["1", "1\n", "1\r\n", "1 ", "1\t", "1\n\n", "1 \r\n"]
off = ["", "\n", "0", "10", " -1", " 1", "1 0", "true", "01", "-1", "1."]
rows = ", ".join(
    '{ "%s", %d }' % (value.encode("unicode_escape").decode(), 1) for value in on
)
rows += ", " + ", ".join(
    '{ "%s", %d }' % (value.encode("unicode_escape").decode(), 0) for value in off
)
program = (
    "#include <stdio.h>\n#include <string.h>\n"
    + function
    + """
struct row { const char* value; int expected; };
static struct row rows[] = { %s };
int main(void) {
  size_t i;
  int failures = 0;
  if (MorphOSEnvValueIsOne(NULL)) { puts("NULL is not off"); ++failures; }
  for (i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
    int actual = MorphOSEnvValueIsOne(rows[i].value);
    if (actual != rows[i].expected) {
      printf("value %%s: expected %%d, got %%d\\n", rows[i].value,
             rows[i].expected, actual);
      ++failures;
    }
  }
  printf("%%lu values, %%d failures\\n",
         (unsigned long)(sizeof(rows) / sizeof(rows[0]) + 1), failures);
  return failures != 0;
}
"""
    % rows
)

with tempfile.TemporaryDirectory() as scratch:
    path = Path(scratch) / "env.c"
    path.write_text(program)
    binary = Path(scratch) / "env"
    build = subprocess.run(
        ["cc", "-std=c99", "-Wall", "-Werror", "-o", str(binary), str(path)],
        capture_output=True,
        text=True,
    )
    if build.returncode:
        sys.exit("env helper did not build:\n" + build.stderr)
    run = subprocess.run([str(binary)], capture_output=True, text=True)
sys.stdout.write(run.stdout)
if run.returncode:
    sys.exit("env helper check FAILED")
print("env-flag host check PASS")
