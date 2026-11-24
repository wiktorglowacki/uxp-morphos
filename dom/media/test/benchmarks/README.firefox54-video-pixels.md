Run `python3 dom/media/test/benchmarks/prepare-firefox54-video-pixels.py NEW_DIRECTORY`.
Merge the two cases into the existing private HTTP browser harness; copy its
SimpleTest adapter as usual. The preparer validates asset hashes and refuses to
overwrite a kit. The original nine-codec baseline and its preparation are unchanged.

The ordinary case requires VP8, VP9, H.264 and Theora (five assertions); the
separate AV1 case explicitly sets media.av1.enabled=true (two assertions). Product
AV1 preferences remain unchanged. The small video-only av1.mp4 is an unmodified
Mozilla test fixture pinned to the immutable source URL in the manifest: 13,089
bytes, 160 by 90, 8-bit YUV420, about one second. It needs no guest audio device.
The selected native configuration uses Dav1d; an AV1 preference and a successful
video alone are not a decoder identity receipt. Correlate native configuration,
artifact hashes and decoder logs. AOM is a separately compiled alternative.

Each fixture runs one warmup and three measured repetitions. After loadeddata,
seek to half duration while paused; capture intrinsic-size Canvas RGBA immediately
after seeked and before play. Require opaque, nonuniform pixels, equal back-to-back
captures and equal hashes over all four identical seeks. Record hashes, actual
capture time, dimensions and decoded frame count if exposed. Hash work runs
outside seek and playback timing. Play to EOS and reset to emptied afterward.
The 15 measured samples appear in MEDIA54 PIXELS JSON assertion messages.

Hashes establish repeatability within a backend/CPU lane. They are not a portable
reference image or collision-proof byte comparison across different decoders,
color conversions or CPUs. Compare pixel signatures separately from timings.
Seeked and emptied do not certify native queue drain or shutdown completion.
The outer harness must attest binaries, effective preferences and results; host
Firefox is only a fixture control. Unsupported codecs remain explicit failures.
