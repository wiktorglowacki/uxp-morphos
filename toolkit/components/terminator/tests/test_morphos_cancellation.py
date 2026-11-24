#!/usr/bin/env python3
"""Exercise the production watchdog loop with a pending runtime cancellation."""
import os
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / "nsTerminator.cpp").read_text()
start = source.index("void\nRunWatchdog(void* arg)")
end = source.index("\n/**", start)
body = source[start:end]
harness = r"""
#include <cassert>
#include <cstdint>
#include <memory>
template<typename T> using UniquePtr = std::unique_ptr<T>;
struct Options { uint32_t crashAfterTicks; };
struct Cancelled {};
struct Crashed {};
static uint32_t gHeartbeat;
static unsigned sleeps, cancellationPoints, requestAfter;
static bool pending;
static void PR_SetCurrentThreadName(char const*) {}
static int usleep(unsigned usec) {
  assert(usec == 1000000);
  if (++sleeps == requestAfter) pending = true;
  return 0;
}
void pthread_testcancel() {
  ++cancellationPoints;
  if (pending) throw Cancelled();
}
#define MOZ_CRASH(message) throw Crashed()
""" + body + r"""
int main() {
  // A live shutdown still observes its original heartbeat crash deadline.
  try { RunWatchdog(new Options{2}); assert(false); }
  catch (Crashed const&) {}
  assert(sleeps == 3 && gHeartbeat == 3 && !pending);
  sleeps = cancellationPoints = gHeartbeat = 0;
  requestAfter = 2;
  try { RunWatchdog(new Options{2}); assert(false); }
#ifdef XP_MORPHOS
  catch (Cancelled const&) {}
  assert(sleeps == 2 && cancellationPoints == 2 && gHeartbeat == 1);
#else
  catch (Crashed const&) {}
  assert(sleeps == 3 && cancellationPoints == 0 && gHeartbeat == 3);
#endif
}
"""

with tempfile.TemporaryDirectory(prefix="terminator-cancel-") as directory:
    cpp = Path(directory) / "check.cpp"
    binary = Path(directory) / "check"
    cpp.write_text(harness)
    for flags in ([], ["-DXP_MORPHOS"]):
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++11", "-Wall",
                        "-Wextra", "-Werror", *flags, str(cpp), "-o", str(binary)],
                       check=True)
        subprocess.run([str(binary)], check=True)
print("Terminator checks passed: live timeout preserved; MorphOS runtime cancellation honored")
