This privileged fixture exercises the actual HTMLMediaElement, VP9/Opus decoders,
image path and audio output. It requires a local clip with both video and audio;
the existing `bbb720-vp9.webm` reference is video only.

Create a small disposable clip from the existing Blender Foundation test asset
(CC BY 3.0, Big Buck Bunny, www.bigbuckbunny.org), without downloading a new asset:

```sh
ffmpeg -hide_banner -loglevel warning -nostdin -n \
  -i ppc-osx-vgpu/vm/guest-extra/content/Video/bbb480-audio.mp4 \
  -t 10 -map 0:v:0 -map 0:a:0 -vf scale=640:360 \
  -c:v libvpx-vp9 -pix_fmt yuv420p -b:v 400k -deadline realtime \
  -cpu-used 6 -row-mt 1 -g 30 -c:a libopus -b:a 64k -ar 48000 -ac 2 \
  /tmp/bbb360-vp9-opus.webm
```

Stage that WebM as `XFER:bbb360-vp9-opus.webm`. Copy this directory into a
disposable browser chrome package; for example, `chrome/avprobe/av-playback.xul`
plus this line in the disposable `chrome/avprobe.manifest`:

```text
content avprobe avprobe/
```

Launch it with `toolkit.defaultChromeURI=chrome://avprobe/content/av-playback.xul`.
Direct file XUL is blocked by this browser. The `src` query parameter accepts an
encoded alternative media URI. `?quit=1` requests normal application shutdown
after the result; it uses nsIAppStartup and does not bypass XPCOM or watchdogs.
Enable the existing media frame statistics preference if it is disabled in the
profile (`media.video_stats.enabled=true`).

The window title and `XFER:av-playback.txt` report `MORPHOS-AV:PASS` or `FAIL`.
Assertions cover metadata/audio presence, advancing playback clock and decoded
and presented frames, pause stability, resume, seeking to 60%, EOS, rewind,
sustained replay and a second EOS. Each wait fails on media errors or a bounded
timeout. Per-phase samples preserve the actual counters and current time.

Record VM audio separately and inspect the PCM. `mozHasAudio` proves the audio
track was selected, while the fixture's PASS alone cannot establish audible
output. This local regression complements an actual YouTube watch-page run.

## H.264/AAC capability and MSE controls

`codec-suite-v1.{xul,js}` is a separate disposable chrome fixture. Register it
under a fresh package name (for example `codecsuitev1`) and copy these existing
`dom/media/test` assets into `XFER:codec-fixtures-v1/`:

* `bipbop.mp4`: 10.031020 seconds, H.264 Main 400×300 + AAC-LC stereo 22050 Hz.
* `small-shot.m4a`: 0.298667 seconds, AAC-LC stereo 48000 Hz.
* `gizmo.webm`: 5.590000 seconds, VP9 560×320 + Opus mono 48000 Hz.
* `seek.webm`: 4 seconds, VP8 320×240, no audio; the MSE control uses the
  exact existing `test_WaitingOnMissingData.html` segment boundaries.

Launch `chrome://codecsuitev1/content/codec-suite-v1.xul?expect=baseline&quit=1`
on the unchanged browser. This deliberately requires media error 4 for both
MP4/AAC files, then actual WebM frame progression/EOS and MSE starvation followed
by recovery/EOS. `expect=enabled` instead requires all three file cases to play
to EOS, with selected audio tracks and actual video frame counters. Unexpected
baseline codec support is a failed baseline assumption, not a decoder defect.
`base=` accepts an encoded alternative asset-directory URI ending in `/`.

The complete JSONL is written to `XFER:codec-suite-v1.jsonl` with prefix
`MORPHOS-CODEC1`, build ID and fixture revision. Preserve that file directly;
freed native RAM records can be incomplete. The script has a five-minute outer
deadline and per-case bounds. `quit=1` uses ordinary application shutdown;
independently record the actual foreground browser return and cleanup trace.
Register a new filename/package revision if the fixture changes, so a profile's
cached chrome script cannot make an old fixture appear to test a new one.

These assertions do not establish audible output. Record only the assigned VM's
audio stream separately. The very short standalone AAC case establishes decode
and EOS, while the MP4 and WebM cases provide longer audio controls. No YouTube
client proof, server response or full YouTube playback is tested here.
