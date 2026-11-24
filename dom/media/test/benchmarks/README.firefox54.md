Run `python3 dom/media/test/benchmarks/prepare-firefox54-media.py NEW_DIRECTORY`.
The directory contains `http/`, `cases.json` and `identity.json` for the existing
private browser harness. Preparation checks every pinned asset hash and refuses
to overwrite a prior kit. Serve the copied tree and its existing SimpleTest
adapter; merge the emitted case into the harness plan. The benchmark needs no
new server endpoint: its 11 assertion messages include `MEDIA54 {json}` records.

Each of nine codecs runs one warmup and three measured repetitions. Audio uses
OfflineAudioContext at 48 kHz, so the MorphOS guest needs no audio device. It
records decode duration and a PCM signature outside the timed interval. Video
fixtures contain no audio; each records loadeddata startup, seek, playback to
EOS, and reset to the DOM emptied event, plus available frame counters. All
payloads are fetched before their timed operation and played from memory blobs;
server latency and HTTP byte-range support are excluded.

Use the same artifact CPU lane, fixture hashes, preferences, VM geometry and
run order when comparing engines. Keep G4/AltiVec and e5500/non-AltiVec results
separate. The outer harness must attest the actual browser binaries and profile
preferences. With the emitted debug preference, the page requests decoder debug
dumps outside measured intervals; correlate `MEDIA54 BACKEND` lines with native
decoder names. A JavaScript row leaves `backend` null because preferences alone
do not prove which fallback decoder ran.

Unsupported codecs, decode errors and operation timeouts are failures, recorded
explicitly. Report medians and ranges across fresh repeated browser processes;
these measurements have no fixed speed threshold. Reset-to-emptied measures DOM
lifecycle latency; it does not prove native decoder shutdown completion or that
all delayed codec frames drained. Those are separate queue/decoder regression
gates for the promise migration. A host Firefox control validates the runner,
not the MorphOS browser or its codec libraries.
