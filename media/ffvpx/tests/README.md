# MP3 component regression

`decode-mp3.c` exercises the real bundled `mp3float` codec with the existing
`dom/media/test/{small-shot,owl-short,notags,id3tags,vbr,vbr-head}.mp3` fixtures.
It requires finite nonempty PCM, drains to EOF, then flushes and decodes again.
Packet sizes come from FFmpeg's MPEG header helper. It does not test the browser
demuxer, MIME aliases, Web Audio, seeking or sound output; those need browser tests.

From the platform source root, after a MorphOS build, with the SDK compiler on
`PATH` (adjust `task_obj` for another object directory):

```sh
task_obj=../obj-morphos
task_ffobjs=$(sed -n 's/^OBJS = //p' \
  "$task_obj/media/ffvpx/libavcodec/libmozavcodec.a.desc" \
  "$task_obj/media/ffvpx/libavcodec/ppc/libmedia_ffvpx_libavcodec_ppc.a.desc" \
  "$task_obj/media/ffvpx/libavutil/libmozavutil.a.desc" \
  "$task_obj/media/ffvpx/libavutil/ppc/libmedia_ffvpx_libavutil_ppc.a.desc")
ppc-morphos-gcc -std=gnu99 -noixemul -pthread -I media/ffvpx \
  media/ffvpx/tests/decode-mp3.c $task_ffobjs \
  "$task_obj/mfbt/morphoscompat/MorphOSCompat.o" \
  -lm -Wl,--build-id=none -o /tmp/decode-mp3
```

The generated object lists avoid stale, unused objects in incremental builds.
Copy the executable and the six fixtures to a disposable guest directory, then
run with their native paths, for example:

```text
XFER:MP3/decode-mp3 XFER:MP3/small-shot.mp3 XFER:MP3/owl-short.mp3 XFER:MP3/notags.mp3 XFER:MP3/id3tags.mp3 XFER:MP3/vbr.mp3 XFER:MP3/vbr-head.mp3
```

Expect six `MP3_COMPONENT_PASS` lines and exit status 0. Without MP3 registration
the codec lookup fails, giving a negative control.

# H.264 slice-context swap host check

From the platform root, run `python3 media/ffvpx/tests/check-h264-slice-swap.py`
with Clang and ASan/UBSan available. It extracts the actual decoder helper and
uses the real FFVPX `H264SliceContext` header to check full object bytes, guards,
a third untouched context and swap reversal. It also checks call/error ordering
in the source. The host layout differs from MorphOS PPC; this is not an H.264
decoding, target stack, playback or performance test. Leak detection is disabled
because it is unavailable in the sandbox; address/undefined checks remain on.
