# MorphOS AHI checks

The backend uses the AHI version 4 streaming API (`CMD_WRITE`) on the default
unit. One pthread ("cubeb AHI pump", 1 MiB stack, priority raised to 1) owns its
message port and a ring of up to 16 linked requests, including open,
completion, abort, wait and close. Cubeb callbacks run on that thread. The
requested latency is the queue depth, split into requests of about 512 frames;
up to 1024 frames this is still two half-latency requests. The Web Audio
default from `get_min_latency` is 8192 frames (16 x 512, ~185 ms at 44.1 kHz);
Gecko's 100 ms media latency becomes nine requests of 490 frames. Each queued
request holds one of the unit's 128 AHI sound slots.

The pump holds priority 1 only within a budget: a token bucket earns 65 % of
wall time and charges the wall time of every boosted render, holding at most
120 ms of continuous boost. With no tokens left the pump renders at the
priority it started with (normally 0), round-robin with the main thread, so a
graph that needs more CPU than the core has drops out instead of locking the
browser out. `BLUEFOX_AHI_BOOST=<percent>` changes the share (the older POWERFOX_AHI_BOOST also works); 100 keeps
priority 1 always, as before. Priorities change only on the pump's own task,
between renders. With the graph statistics on, each `PFGS` line in
`pfgraph.log` is followed by a `PFAHI` line with the pump's priority, queue,
boost time, tokens, priority switches and late sends.
The context checks the same Unit 0 used for output. It offers 44.1 kHz as a
client-rate hint; AHI mixes each request's source rate into the user's selected
Unit 0 mode. It does not query or allocate the separate Music unit, read private
AHI structures, select a hardware mode, or change AHI master volume or global
flush/stop state.

Supported output is mono or stereo, native endian Float32 or signed 16-bit,
1–192 kHz. Float samples are clipped and converted to native signed 16-bit;
NaNs become silence. Capture, explicit device IDs, device enumeration and
notification are unsupported. Per-stream volume is applied to new requests, so a change is heard after the
queued audio.
Position counts completed frames; latency counts submitted frames not yet
completed. These advance in request-sized steps. A short callback drains exactly
the returned frames before `DRAINED`. Stop aborts/waits only this stream's queued
requests, oldest first (AHI's AbortIO ends the rest of the linked chain), and
acknowledges after its last callback; restart starts new requests, so no stale
queued audio is replayed. Frames discarded by stop are added to the playback
position, because AudioStream maps the position onto the frames it wrote.
Destroy joins the owner before freeing sample buffers or synchronization objects.

The API reference is Martin Blom's [AHI device interface guide](https://www.lysator.liu.se/ahi/v4-site/files/ahi/doc/ahidev_14.html).
The SDK types/vectors and Odyssey's `AcinerellaAudioDecoder.cpp` supply the native
open/base/ownership conventions. This implementation needs no interrupt hook.

Run the focused host checks from any directory:

```sh
media/libcubeb/tests/morphos/check-host.sh
```

They compile the actual backend against a small AHI model which enforces owning
task access and counts every request, abort, wait, open, close and allocation.
It deliberately destroys `io_Length` on completion, as AHI only promises valid
completion data in `io_Actual`. Requests play back to back in real time; a send
after the queue has run dry counts as an underrun. Links must chain to the
newest queued request, and AbortIO must start at the oldest live request and
ends every request after it, as ahi.device does. Cases cover float/S16 conversion, format/input
validation, preferred-rate hint, unavailable Music with usable Unit 0,
initialization failures, exact short-callback drain,
repeated and concurrent start/stop, restart, held hardware requests, and
data/device errors. Queue cases cover the request split, the pump's name and
stack, priming the full chain, a 100 ms pump stall (underruns with the old
882-frame queue, none with the default), pause/resume position and fresh audio,
stop or destroy during a callback, and drain through a deep queue. A
deterministic single-CPU model of Exec scheduling (strict priorities,
round-robin quanta of 4/20/80 ms, a main thread that always wants the CPU)
runs the real pacing code against fixed priority 1; real threads check that
slow renders drop the pump's priority, that `BLUEFOX_AHI_BOOST=100` never
does, and that the PFAHI line works only on the pump thread. The run takes
about fifteen seconds.
This does not prove an AHI driver emits PCM; run the native probe as well.

The native `tone.c` uses public cubeb calls. From the platform root, build it
with the configured MorphOS cross compiler and the browser's exported headers:

```sh
ppc-morphos-gcc -noixemul -D_NO_PPCINLINE -DUSE_AHI -std=gnu99 -O2 -Wall \
  -I ../obj-morphos/dist/include \
  media/libcubeb/src/cubeb.c media/libcubeb/src/cubeb_ahi.c \
  media/libcubeb/tests/morphos/tone.c -lpthread -lm -o /tmp/cubeb-ahi-tone
```

Stage the routing preferences explicitly. The development `dev.iso` mounted
as `EXTRA:` does not necessarily contain the `Sound/` helpers from the separate
QEMU guest-extra tree. For AppleI2S, copy the host file
`ppc-osx-vgpu/vm/guest-extra/content/Sound/ahi-applei2s.prefs` into the transfer
volume as `XFER:ahi-applei2s.prefs`, then run in the private development VM:

```text
Copy XFER:ahi-applei2s.prefs ENV:Sys/ahi.prefs
```

Keep the existing volatile file for restoration if the VM has one, and do not
write `ENVARC:` or the regular machine's persistent preferences. This file sets
AHI units 0–3 and the music unit to AppleI2S at 44.1 kHz. The VM must use an
AppleI2S-capable model, such as the runner's `PowerMac10,1` default. Optional USB
routing uses the corresponding `Sound/ahi.prefs` file and the runner's USB audio
option instead. Capture host PCM with
`MORPHOS_AUDIO=wav:/absolute/capture.wav`.

The probe plays a two-second 440 Hz Float32 stereo tone, restarts for one second
at quarter stream volume, then plays native S16 mono and stops an active stream.
Require `CUBEB-AHI-PROBE:PASS`, return code zero, nonzero captured PCM with the
expected frequency/volume change, browser WebAudio samples, and clean browser
exit. A host check or successful native build alone does not establish those VM
results.

## Privileged browser fixture

Copy `browser-audio.xul` and this directory's `chrome.manifest` into an
`audio-review/` directory in the privately staged browser tree. Add this line to
that tree's root `chrome.manifest`:

```text
manifest audio-review/chrome.manifest
```

Set the following preference in the private review profile's `user.js`, then
launch the staged browser normally with that profile:

```js
user_pref("toolkit.defaultChromeURI", "chrome://audioreview/content/browser-audio.xul");
```

Use this preference rather than a `-chrome chrome://...` argument: the latter
triggered a MorphOS volume requester in the first development VM attempt.
The fixture temporarily
enables the existing `media.autoplay.enabled` preference, restoring its previous
user/default state before quit; it needs no physical click.

It connects an actual `AudioContext` sine oscillator through gain to the real
audio destination. It requires 1.5 seconds of advancing audio time at 440 Hz and
gain 0.3, then freezes the clock with suspend, resumes at 880 Hz and gain 0.075,
requires another 1.5 seconds of audio time, and closes the context. Each step
rewrites `XFER:browser-audio-review.txt` with state/time diagnostics. Require the
final `PASS running advance suspend resume advance close` line and normal
browser return code zero. The final line requests normal `eAttemptQuit`.

A 10-second per-phase deadline and a 30-second overall timeout report `FAIL`
and still attempt normal quit if the context stays suspended, the audio clock
stalls, or lifecycle promises do not resolve. Pair the report with host WAV
capture showing 440/880 Hz and the fourfold amplitude change; an advancing
WebAudio clock alone does not prove physical PCM output.

## VM verification status

The native tone and browser WebAudio fixtures pass in the private mac99 VM
using the direct preference copy and defaultChromeURI above. Host capture
contains the expected 440/880 Hz PCM and fourfold volume/gain change.
Evidence is recorded in workspace `dev/notes/AHI-AUDIO-2026-10-23.md`.
Actual native and browser process returns also pass with the integrated
shutdown repair. Real hardware and alternate AHI drivers remain untested.
