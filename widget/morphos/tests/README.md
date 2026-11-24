Run `python3 widget/morphos/tests/test_system_pen_color.py` from the platform
directory for the host check of the native success indicator and RGB conversion.

Open `native-input.html` as the VM homepage and drive it with native/QMP input.
Enable `browser.dom.window.dump.enabled` to collect the `WIDGET-REVIEW` assertions.
The page first checks that the system Menu/MenuText color pair is opaque and
distinct (keep the default `ui.use_standins_for_native_colors=false`).
Set `prompts.tab_modal.enabled=false` in this disposable profile so the modal
test opens a native dialog and exercises `nsIWidget::Enable(false)`.

The blue target is at content coordinates (20,20) through (484,92). Send three
left clicks at one point within the native double-click interval. Expect down,
up and click details 1,2,3 and one trusted dblclick with detail 2. A right-click
must produce a trusted contextmenu with button/buttons 2. After the native
modal test, inspect `INPUTTRACE` for `input-blocked` records from the parent;
its keys, scrolling, close gadget and activation callbacks must be suppressed.
After dismissing it, require `PASS modal event loop resumes`, then repeat the
modal and activation-close checks to catch shared native-message-port damage.
The focus-close test destroys a native window synchronously during activation.

Run `python3 widget/morphos/tests/test_native_resize.py` for the production
native size-limit conversion and surface/layer lifetime check. In a disposable
VM profile open `native-resize.html` in the ordinary browser. Drag the native
lower-right size gadget smaller and larger, then click the lower-right button
and type into the lower-left input after each drag. Require `RESIZE-REVIEW PASS
shrink`, `PASS grow`, and trusted click/input records at the resized viewport.
The blue frame and both colored panels must repaint to the new content edges;
verify screenshots, since a resize event alone does not prove repainting.
Check that dragging below the chrome's minimum stops at its native limits.

Native clipboard regression
---------------------------

`python3 widget/morphos/tests/test_clipboard.py` compiles the actual adapter and
base clipboard methods against small SDK/XPCOM doubles. It checks Unicode/UTF-8,
HTML, external overwrite, repeated transferables, private/empty/malformed data,
library/read/write failures, reentrant providers/owners and balanced lifetimes.
The original in-process source is a compiled native-write negative control.
Add `--sdk-check` to compile the actual library lifetime and native write clause
against the installed MorphOS SDK with `-Werror`.

Build the independent native peer from the platform directory:

```
ppc-morphos-gcc -noixemul -D_NO_PPCINLINE -std=gnu99 -O2 -Wall -Wextra \
  widget/morphos/tests/clipboard-native.c -o /tmp/morphos-clipboard-native
```

In a private VM only, stage the peer plus `clipboard-probe.xul` and
`clipboard-probe.js` in a temporary chrome package, e.g. `clipboardprobe/` with
`content clipboardprobe clipboardprobe/` in a temporary manifest. Set the private
profile's `browser.chromeURL` (Basilisk's actual window consumer) to
`chrome://clipboardprobe/content/clipboard-probe.xul`, and enable
`browser.dom.window.dump.enabled`. The profile must be writable.

Start `Run >XFER:clipboard-peer-launch.out <NIL: XFER:clipboard-native exchange`
before launching the ordinary browser synchronously. The peer initializes the
XFER state files; the browser waits for its `ready` state. Do not start another
clipboard writer during the automated exchange. It deliberately replaces the
private VM's global clipboard with fixed test strings.

The browser publishes multiline Unicode/astral text plus HTML. The independent
native app reads both, replaces them, and verifies that republishing the same
transferable really writes again. It then writes a valid empty FTXT through
clipboard.device, followed by a final plain-text clip. Browser checks require
fresh external text/HTML, no stale private formats, empty-clip failure, logical
empty preserving native data, and failed empty/NUL copies preserving it too.
`WriteClipText` itself cannot write empty text, so empty input is a reported
failure, never a successful no-op.

Require browser `MORPHOS-CLIPBOARD:PASS` plus actual caller return 0 and a complete
zero-trap cleanup trace; peer `MORPHOS-CLIPBOARD-NATIVE-DONE rc=0`; complete
`XFER:clipboard-{browser,native}-results.jsonl` and the final `done` browser state.
After actual browser return, run `XFER:clipboard-native verify-final` synchronously
and require return 0. This is the separate check that browser shutdown leaves
the native clipboard intact. A normal fixture title alone is not exit proof.

Images/private flavors and native drag-and-drop remain unsupported. Text/HTML
reads always query the native library; there is no ownership-token guess or
retained private cache. HTML export requires a plain-text representation too.
The eager native copy releases its logical owner immediately after publication;
`EmptyClipboard` only releases logical state and does not erase system data.

Native wheel press/release regression
------------------------------------

Run `python3 widget/morphos/tests/test_native_wheel.py` from the platform
directory. It compiles the actual RAWKEY case and `DispatchWheel` with small
host stubs, checks every 16-bit code, equal up/down press-release streams,
trusted line-mode event metadata and unchanged ordinary key releases. A single
optional argument selects a frozen `nsWindow.cpp` for the retained old-source
negative control. Wheel releases are consumed, never converted into a second
scroll tick.

This proves the source routing contract, not receipt from a physical mouse or
a browser scrolling/performance result. A native local-page check should record
trusted DOM wheel direction/counts and settled scroll position in both
directions; QMP acknowledgement alone does not prove guest receipt. Keep the
user's physical-wheel diagnosis open unless the relevant native code sequence
is observed.

Native event-drain fairness
---------------------------

Run `python3 widget/morphos/tests/test_native_event_budget.py` from the platform
directory. It compiles the actual event-loop/drain bodies with a deterministic
port and interval clock. Finite and replenished native input must yield to the
existing paint pass after 10 ms, retain every event/reply in FIFO order and
service pending messages without waiting on a cleared signal. Empty/short
batches, interval wrap and an indivisible slow callback are also checked. An
optional frozen `nsAppShell.cpp` argument supports the old-source negative
control. This is source fairness proof, not native event-rate, CPU-saving or
physical-wheel evidence; a single synchronous callback can exceed the budget.

RAM surface storage, format and snapshots
-----------------------------------------

Run `python3 widget/morphos/tests/test_surface_format.py` from the platform
source directory. This is the active RAM-storage gate: it compiles the entire
actual WindowSurfaceMorphOS header/source and eight actual Cairo snapshot/bit
methods against small native API doubles and host Cairo, under ASan/UBSan. It
requires Python 3, clang++ (or `CXX`), pkg-config and Cairo development headers.
One compilation models the MorphOS `SIZE_MAX=UINT32_MAX` extent bound on the
host; `--host-size` optionally checks the host-size bound. Neither mode is a
PowerPC ABI or byte-order test. `--output PATH` writes a source-pinned JSON
receipt. LeakSanitizer is disabled under the host tracer; native allocation/release,
Cairo borrow/release and native lock/unlock counts must still balance.

The gate preserves planar/format/fallback/allocation-failure checks, adds dirty
upload padding/canaries, invalid metadata and overflow bounds, and asserts that
logical paints never hold a native mapping. Native mapping changes must preserve
the owned RAM target. Library/Cairo calls are rejected while the mock native map
is held. The actual generated unpremultiply table is checked against an
independent arithmetic oracle for all 65,536 alpha/channel combinations, padded
RAM rectangles, unchanged premultiplied source and failure cleanup. Held source
and destination snapshots survive conversion and Free; retained DrawTargets own
their backing storage. The compiled PPC mapping interval still needs separate
object/disassembly and native gates.

The former `mLockedBase`-backed test doubles, cache rebuild on native remapping,
and native-lock-during-paint assertions modeled the retired storage API. They
are replaced by the owned-RAM/logical-lock/dirty-upload oracles above. The old
pre-fix C++ source is incompatible with the new class header, so this script no
longer compiles that old-source negative control. The frozen app experiment
`morphos/experiments/native-window-snapshot/check.py` remains historical 496
bitmap-storage evidence; do not run it as the current RAM-storage gate.

Transparent popup presentation
------------------------------

Run `python3 widget/morphos/tests/test_popup_alpha.py` from the platform
source directory, together with `test_surface_format.py` above. Pixel/alpha,
padding, storage and snapshot checks run once in the shared surface gate. The
popup test compiles the actual mode and transparent-clear bodies and preserves
unsupported-screen, native mode-readback failure, opaque-window, virtual-child,
resize/allocation fallback and repeated-damage/transform-restoration checks.
It also checks source ordering: alpha conversion, selected-surface dirty upload,
then native blit; failed uploads must skip the blit.

The separate native alpha discriminator establishes the native compositor's
straight-alpha contract; host tests do not establish driver behavior. A browser
smoke must exercise an arrow panel and an ordinary menu, dismiss/reopen them,
resize the opaque browser, type after dismissal, and prove normal return/OFF.
No physical R500 alpha/compositor result is implied by the VM.

Fullscreen completion: `python3 widget/morphos/tests/test_fullscreen.py` compiles
the actual method against lifecycle/geometry stubs, including minimize during
fullscreen, duplicate requests, reentry and listener destruction; five broken
variants must fail. This checks control flow, not Gecko/Intuition or live video.
The 28 October private VM also passed one local video enter/Escape cycle with
DOM completion, changing video pixels in all three phases, restored geometry
and normal browser exit. Live YouTube and physical fullscreen remain untested.

The friend-upload path checks allocation-time BGRA selection, dirty conversion,
UWORD fallback, source lifetime through WaitBlit and retained snapshots. Native
MorphOS3.21 count returns were unreliable despite exact golden pixel readback,
so returned counts are advisory as in OWB, not a simulated short-upload error
contract. Host mocks do not prove native driver alpha behavior or speed.
