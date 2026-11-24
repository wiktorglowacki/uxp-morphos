/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "FFmpegLibWrapper.h"
#include "FFmpegLog.h"
#include "MediaPrefs.h"
#include "mozilla/PodOperations.h"
#include "mozilla/Types.h"
#include "PlatformDecoderModule.h"
#include "prlink.h"

#ifdef XP_DARWIN
  #include <dlfcn.h>
  #include <libgen.h>
  #include <mach-o/dyld.h>
#endif /* XP_DARWIN */

#ifdef XP_MORPHOS
/* MorphOS has no loadable POSIX DSOs: libmozavutil/libmozavcodec are folded
 * into the binary (see DSO-AUDIT.md section 4.11) and the entry points are
 * bound directly instead of being resolved from a loaded library.  Only the
 * functions this ffvpx provides are reachable; the FFmpeg 58-era names stay
 * null, exactly as the dynamic loader would leave them. */
#include <string.h>

extern "C" {
unsigned avcodec_version(void);
AVCodecContext* avcodec_alloc_context3(const AVCodec* codec);
int avcodec_close(AVCodecContext* avctx);
AVCodec* avcodec_find_decoder(int id);
void avcodec_flush_buffers(AVCodecContext* avctx);
int avcodec_open2(AVCodecContext* avctx, const AVCodec* codec,
                  AVDictionary** options);
void av_init_packet(AVPacket* pkt);
AVCodecParserContext* av_parser_init(int codec_id);
void av_parser_close(AVCodecParserContext* s);
int av_parser_parse2(AVCodecParserContext* s, AVCodecContext* avctx,
                     uint8_t** poutbuf, int* poutbuf_size,
                     const uint8_t* buf, int buf_size, int64_t pts,
                     int64_t dts, int64_t pos);
int avcodec_send_packet(AVCodecContext* avctx, const AVPacket* avpkt);
int avcodec_receive_frame(AVCodecContext* avctx, AVFrame* frame);
AVPacket* av_packet_alloc(void);
void av_packet_free(AVPacket** pkt);
void av_log_set_level(int level);
void* av_malloc(size_t size);
void av_freep(void* ptr);
AVFrame* av_frame_alloc(void);
void av_frame_free(AVFrame** frame);
void av_frame_unref(AVFrame* frame);
void av_frame_move_ref(AVFrame* dst, AVFrame* src);
}

namespace {

struct StaticAVSymbol
{
  const char* name;
  PRFuncPtr addr;
};

const StaticAVSymbol gStaticAVSymbols[] = {
  { "avcodec_version", (PRFuncPtr)&::avcodec_version },
  { "avcodec_alloc_context3", (PRFuncPtr)&::avcodec_alloc_context3 },
  { "avcodec_close", (PRFuncPtr)&::avcodec_close },
  { "avcodec_find_decoder", (PRFuncPtr)&::avcodec_find_decoder },
  { "avcodec_flush_buffers", (PRFuncPtr)&::avcodec_flush_buffers },
  { "avcodec_open2", (PRFuncPtr)&::avcodec_open2 },
  { "av_init_packet", (PRFuncPtr)&::av_init_packet },
  { "av_parser_init", (PRFuncPtr)&::av_parser_init },
  { "av_parser_close", (PRFuncPtr)&::av_parser_close },
  { "av_parser_parse2", (PRFuncPtr)&::av_parser_parse2 },
  { "avcodec_send_packet", (PRFuncPtr)&::avcodec_send_packet },
  { "avcodec_receive_frame", (PRFuncPtr)&::avcodec_receive_frame },
  { "av_packet_alloc", (PRFuncPtr)&::av_packet_alloc },
  { "av_packet_free", (PRFuncPtr)&::av_packet_free },
  { "av_log_set_level", (PRFuncPtr)&::av_log_set_level },
  { "av_malloc", (PRFuncPtr)&::av_malloc },
  { "av_freep", (PRFuncPtr)&::av_freep },
  { "av_frame_alloc", (PRFuncPtr)&::av_frame_alloc },
  { "av_frame_free", (PRFuncPtr)&::av_frame_free },
  { "av_frame_unref", (PRFuncPtr)&::av_frame_unref },
  { "av_frame_move_ref", (PRFuncPtr)&::av_frame_move_ref },
  { "av_tx_init", (PRFuncPtr)&::av_tx_init },
  { "av_tx_uninit", (PRFuncPtr)&::av_tx_uninit },
};

PRFuncPtr
MozAVSymbol(const char* aName)
{
  for (const StaticAVSymbol& sym : gStaticAVSymbols) {
    if (strcmp(sym.name, aName) == 0) {
      return sym.addr;
    }
  }
  return nullptr;
}

} // namespace
#endif /* XP_MORPHOS */

#define AV_LOG_WARNING 24

namespace mozilla
{

FFmpegLibWrapper::FFmpegLibWrapper()
{
  PodZero(this);
}

FFmpegLibWrapper::~FFmpegLibWrapper()
{
  Unlink();
}

FFmpegLibWrapper::LinkResult
FFmpegLibWrapper::Link()
{
#ifndef XP_MORPHOS
  if (!mAVCodecLib || !mAVUtilLib) {
    Unlink();
    return LinkResult::NoProvidedLib;
  }
#endif

  avcodec_version =
#ifdef XP_MORPHOS
    (decltype(avcodec_version))MozAVSymbol("avcodec_version");
#elif defined(XP_DARWIN)
    (decltype(avcodec_version))dlsym(mAVCodecLib, "avcodec_version");
#else
    (decltype(avcodec_version))PR_FindSymbol(mAVCodecLib, "avcodec_version");
#endif
  if (!avcodec_version) {
    Unlink();
    return LinkResult::NoAVCodecVersion;
  }
  uint32_t version = avcodec_version();
  uint32_t macro = (version >> 16) & 0xFFu;
  mVersion = static_cast<int>(macro);
  uint32_t micro = version & 0xFFu;

  enum {
    AV_FUNC_AVUTIL_MASK = 1 << 8,
    AV_FUNC_58 = 1 << 0,
    AV_FUNC_59 = 1 << 1,
    AV_FUNC_60 = 1 << 2,
    AV_FUNC_61 = 1 << 3,
    AV_FUNC_AVUTIL_58 = AV_FUNC_58 | AV_FUNC_AVUTIL_MASK,
    AV_FUNC_AVUTIL_59 = AV_FUNC_59 | AV_FUNC_AVUTIL_MASK,
    AV_FUNC_AVUTIL_60 = AV_FUNC_60 | AV_FUNC_AVUTIL_MASK,
    AV_FUNC_AVUTIL_61 = AV_FUNC_61 | AV_FUNC_AVUTIL_MASK,
    AV_FUNC_AVCODEC_ALL = AV_FUNC_58 | AV_FUNC_59 | AV_FUNC_60 | AV_FUNC_61,
    AV_FUNC_AVUTIL_ALL = AV_FUNC_AVCODEC_ALL | AV_FUNC_AVUTIL_MASK
  };

  switch (macro) {
    case 58:
      version = AV_FUNC_58;
      break;
    case 59:
      version = AV_FUNC_59;
      break;
    case 60:
      version = AV_FUNC_60;
      break;
    case 61:
      version = AV_FUNC_61;
      break;
    default:
      FFMPEG_LOG("Unknown avcodec version: %d", macro);
      Unlink();
      return LinkResult::UnknownFFMpegVersion;
  }

#ifdef XP_DARWIN
#define AV_FUNC_OPTION(func, ver)                                                     \
  if ((ver) & version) {                                                       \
    if (!(func = (decltype(func))dlsym(((ver) & AV_FUNC_AVUTIL_MASK) ? mAVUtilLib : mAVCodecLib, #func))) { \
      FFMPEG_LOG("Couldn't load function " #func);                             \
    }                                                                          \
  } else {                                                                     \
    func = (typeof(func))nullptr;                                              \
  }
#elif defined(XP_MORPHOS)
#define AV_FUNC_OPTION(func, ver)                                              \
  if ((ver) & version) {                                                       \
    if (!(func = (decltype(func))MozAVSymbol(#func))) {                        \
      FFMPEG_LOG("Couldn't load function " #func);                             \
    }                                                                          \
  } else {                                                                     \
    func = (decltype(func))nullptr;                                            \
  }
#else
#define AV_FUNC_OPTION(func, ver)                                              \
  if ((ver) & version) {                                                       \
    if (!(func = (decltype(func))PR_FindSymbol(((ver) & AV_FUNC_AVUTIL_MASK) ? mAVUtilLib : mAVCodecLib, #func))) { \
      FFMPEG_LOG("Couldn't load function " # func);                            \
    }                                                                          \
  } else {                                                                     \
    func = (decltype(func))nullptr;                                            \
  }
#endif /* XP_DARWIN */

#define AV_FUNC(func, ver)                                                     \
  AV_FUNC_OPTION(func, ver)                                                    \
  if ((ver) & version && !func) {                                              \
    Unlink();                                                                  \
    return LinkResult::MissingFFMpegFunction;                                  \
  }

  AV_FUNC(av_lockmgr_register, AV_FUNC_58)
  AV_FUNC(avcodec_alloc_context3, AV_FUNC_AVCODEC_ALL)
  AV_FUNC(avcodec_close, AV_FUNC_AVCODEC_ALL)
  AV_FUNC(avcodec_decode_audio4, AV_FUNC_58)
  AV_FUNC(avcodec_decode_video2, AV_FUNC_58)
  AV_FUNC(avcodec_find_decoder, AV_FUNC_AVCODEC_ALL)
  AV_FUNC(avcodec_flush_buffers, AV_FUNC_AVCODEC_ALL)
  AV_FUNC(avcodec_open2, AV_FUNC_AVCODEC_ALL)
  AV_FUNC(avcodec_register_all, AV_FUNC_58)
  AV_FUNC(av_init_packet, (AV_FUNC_58 | AV_FUNC_59 | AV_FUNC_60))
  AV_FUNC(av_parser_init, AV_FUNC_AVCODEC_ALL)
  AV_FUNC(av_parser_close, AV_FUNC_AVCODEC_ALL)
  AV_FUNC(av_parser_parse2, AV_FUNC_AVCODEC_ALL)
  AV_FUNC(avcodec_send_packet, AV_FUNC_AVCODEC_ALL)
  AV_FUNC(avcodec_receive_frame, AV_FUNC_AVCODEC_ALL)
  AV_FUNC(av_packet_alloc, AV_FUNC_61)
  AV_FUNC(av_packet_free, AV_FUNC_61)
  AV_FUNC(av_log_set_level, AV_FUNC_AVUTIL_ALL)
  AV_FUNC(av_malloc, AV_FUNC_AVUTIL_ALL)
  AV_FUNC(av_freep, AV_FUNC_AVUTIL_ALL)
  AV_FUNC(av_frame_alloc, AV_FUNC_AVUTIL_ALL)
  AV_FUNC(av_frame_free, AV_FUNC_AVUTIL_ALL)
  AV_FUNC(av_frame_unref, AV_FUNC_AVUTIL_ALL)
  AV_FUNC_OPTION(av_frame_move_ref, AV_FUNC_AVUTIL_ALL)
  AV_FUNC_OPTION(av_frame_get_colorspace, AV_FUNC_AVUTIL_58)
  AV_FUNC_OPTION(av_frame_get_color_range, AV_FUNC_AVUTIL_58)
  AV_FUNC_OPTION(av_tx_init, AV_FUNC_AVUTIL_ALL)
  AV_FUNC_OPTION(av_tx_uninit, AV_FUNC_AVUTIL_ALL)
#undef AV_FUNC
#undef AV_FUNC_OPTION

  if (avcodec_register_all) {
    avcodec_register_all();
  }
#ifdef DEBUG
  av_log_set_level(AV_LOG_WARNING);
#endif

  return LinkResult::Success;
}

void
FFmpegLibWrapper::Unlink()
{
  if (av_lockmgr_register) {
    // Registering a null lockmgr cause the destruction of libav* global mutexes
    // as the default lockmgr that allocated them will be deregistered.
    // This prevents ASAN and valgrind to report sizeof(pthread_mutex_t) leaks.
    av_lockmgr_register(nullptr);
  }
  if (mAVUtilLib && mAVUtilLib != mAVCodecLib) {
  #ifdef XP_DARWIN
    dlclose(mAVUtilLib);
  #else
    PR_UnloadLibrary(mAVUtilLib);
  #endif
  }
  if (mAVCodecLib) {
  #ifdef XP_DARWIN
    dlclose(mAVCodecLib);
  #else
    PR_UnloadLibrary(mAVCodecLib);
  #endif
  }
  PodZero(this);
}

} // namespace mozilla
