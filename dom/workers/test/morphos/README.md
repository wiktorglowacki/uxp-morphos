Manual MorphOS VM worker regression. Register this directory as an isolated
chrome package in a disposable browser copy, then set toolkit.defaultChromeURI
to chrome://portreview/content/worker-review.xul. Copy
js/src/jit-test/tests/morphos/abi-regressions.js alongside worker-review.js.

Set review.mode (integer) to 0, 1 or 2. For mode 0 set PF_NOJIT=1 and PF_JIT=2
in both local and global guest environment and enable baselinejit/ion/native_regexp
prefs. For mode 1/2 unset PF_NOJIT completely, set PF_JIT to the mode in both
environments, and disable those three prefs. Disable Ion off-thread compilation
and parallel parsing in every disposable profile.

Each worker runs the arithmetic, Boolean and Handle tests three times. The
chrome harness flips all three prefs between runs. Inspect the live native
worker-init and worker-options traces: expected baseline/ion/regexp are
0/0/0, 1/0/1 and 1/1/1 respectively, unchanged by both preference updates.
Run each mode in a fresh VM with -no-remote. The final report is written to
XFER:worker-tierN.txt and remains visible. Browser shutdown is a separate gate.
crypto.getRandomValues checks OS service integration, not entropy quality.
