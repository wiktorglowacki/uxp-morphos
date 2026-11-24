/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "mozilla/TaskQueue.h"

#include "nsThreadUtils.h"
#include "ImageContainer.h"

#include "MediaInfo.h"
#include "MediaPrefs.h"
#include "VPXDecoder.h"
#include "MP4Decoder.h"
#include "mozilla/layers/KnowsCompositor.h"

#include "FFmpegVideoDecoder.h"
#include "FFmpegLog.h"
#include "FFmpegUtils.h"
#ifdef XP_MORPHOS
#include "VideoLimits.h"
#include "mozilla/CheckedInt.h"
#endif
#include "mozilla/PodOperations.h"
#include "mozilla/ScopeExit.h"
#include "prsystem.h" // for PR_GetNumberOfProcessors

#include "libavutil/pixfmt.h"

typedef mozilla::layers::Image Image;
typedef mozilla::layers::PlanarYCbCrImage PlanarYCbCrImage;

namespace mozilla
{

/**
 * FFmpeg calls back to this function with a list of pixel formats it supports.
 * We choose a pixel format that we support and return it.
 * For now, we just look for YUV420P, YUVJ420P and YUV444 as those are the only
 * only non-HW accelerated format supported by FFmpeg's H264 and VP9 decoder.
 */
static AVPixelFormat
ChoosePixelFormat(AVCodecContext* aCodecContext, const AVPixelFormat* aFormats)
{
  FFMPEG_LOG("Choosing FFmpeg pixel format for video decoding.");
  for (; *aFormats > -1; aFormats++) {
    switch (*aFormats) {
      case AV_PIX_FMT_YUV444P:
        FFMPEG_LOG("Requesting pixel format YUV444P.");
        return AV_PIX_FMT_YUV444P;
      case AV_PIX_FMT_YUV420P:
        FFMPEG_LOG("Requesting pixel format YUV420P.");
        return AV_PIX_FMT_YUV420P;
      case AV_PIX_FMT_YUVJ420P:
        FFMPEG_LOG("Requesting pixel format YUVJ420P.");
        return AV_PIX_FMT_YUVJ420P;
      case AV_PIX_FMT_GBRP:
        FFMPEG_LOG("Requesting pixel format GBRP.");
        return AV_PIX_FMT_GBRP;
      default:
        break;
    }
  }

  NS_WARNING("FFmpeg does not share any supported pixel formats.");
  return AV_PIX_FMT_NONE;
}

FFmpegVideoDecoder<LIBAV_VER>::PtsCorrectionContext::PtsCorrectionContext()
  : mNumFaultyPts(0)
  , mNumFaultyDts(0)
  , mLastPts(INT64_MIN)
  , mLastDts(INT64_MIN)
{
}

int64_t
FFmpegVideoDecoder<LIBAV_VER>::PtsCorrectionContext::GuessCorrectPts(int64_t aPts, int64_t aDts)
{
  int64_t pts = AV_NOPTS_VALUE;

  if (aDts != int64_t(AV_NOPTS_VALUE)) {
    mNumFaultyDts += aDts <= mLastDts;
    mLastDts = aDts;
  }
  if (aPts != int64_t(AV_NOPTS_VALUE)) {
    mNumFaultyPts += aPts <= mLastPts;
    mLastPts = aPts;
  }
  if ((mNumFaultyPts <= mNumFaultyDts || aDts == int64_t(AV_NOPTS_VALUE)) &&
      aPts != int64_t(AV_NOPTS_VALUE)) {
    pts = aPts;
  } else {
    pts = aDts;
  }
  return pts;
}

void
FFmpegVideoDecoder<LIBAV_VER>::PtsCorrectionContext::Reset()
{
  mNumFaultyPts = 0;
  mNumFaultyDts = 0;
  mLastPts = INT64_MIN;
  mLastDts = INT64_MIN;
}

FFmpegVideoDecoder<LIBAV_VER>::FFmpegVideoDecoder(FFmpegLibWrapper* aLib,
  TaskQueue* aTaskQueue,
  const VideoInfo& aConfig,
  KnowsCompositor* aAllocator, ImageContainer* aImageContainer, bool aLowLatency)
  : FFmpegDataDecoder(aLib, aTaskQueue, GetCodecId(aConfig.mMimeType))
  , mImageAllocator(aAllocator)
  , mImageContainer(aImageContainer)
  , mInfo(aConfig)
  , mCodecParser(nullptr)
  , mLastInputDts(INT64_MIN)
  , mLowLatency(aLowLatency)
{
  MOZ_COUNT_CTOR(FFmpegVideoDecoder);
  // Use a new MediaByteBuffer as the object will be modified during initialization.
  mExtraData = new MediaByteBuffer;
  mExtraData->AppendElements(*aConfig.mExtraData);
}

RefPtr<MediaDataDecoder::InitPromise>
FFmpegVideoDecoder<LIBAV_VER>::Init()
{
  if (NS_FAILED(InitDecoder())) {
    return InitPromise::CreateAndReject(NS_ERROR_DOM_MEDIA_FATAL_ERR, __func__);
  }

  return InitPromise::CreateAndResolve(TrackInfo::kVideoTrack, __func__);
}

void
FFmpegVideoDecoder<LIBAV_VER>::InitCodecContext()
{
  mCodecContext->width = mInfo.mImage.width;
  mCodecContext->height = mInfo.mImage.height;

  // We use the same logic as libvpx in determining the number of threads to use
  // so that we end up behaving in the same fashion when using ffmpeg as
  // we would otherwise cause various crashes (see bug 1236167)
  int decode_threads = 1;
  if (mInfo.mDisplay.width >= 2048) {
    decode_threads = 8;
  } else if (mInfo.mDisplay.width >= 1024) {
    decode_threads = 4;
  } else if (mInfo.mDisplay.width >= 320) {
    decode_threads = 2;
  }

  if (mLowLatency) {
    mCodecContext->flags |= AV_CODEC_FLAG_LOW_DELAY;
    mCodecContext->thread_type = FF_THREAD_SLICE;
  } else {
    decode_threads = std::min(decode_threads, PR_GetNumberOfProcessors() - 1);
    decode_threads = std::max(decode_threads, 1);
    mCodecContext->thread_count = decode_threads;
    if (decode_threads > 1) {
      mCodecContext->thread_type = FF_THREAD_SLICE | FF_THREAD_FRAME;
    }
  }

  // Optional loop-filter (deblocking) skip, off by default. The value is an
  // AVDiscard number: 8 non-reference frames, 16 bidirectional, 32 non-key,
  // 48 all. Honoured by the H.264 and VP8 decoders; read once per decoder.
  int32_t skipLoopFilter = MediaPrefs::PDMFFVPXSkipLoopFilter();
#ifdef XP_MORPHOS
  // Above 480p one e5500 core runs out of time (720p60 H.264: ~27 frames/s),
  // and deblocking is a fifth to a third of H.264 decode time. With no level
  // set above, sources above the pref skip it on every frame but the IDR
  // frames (FFmpeg's H.264 NONKEY test; the error this leaves is reset at each
  // IDR, which starts every YouTube segment). The test is on the short side,
  // which is what YouTube's level names count: portrait 480x854 and 360x640
  // are 480p and 360p and keep the full filter like 854x480.
  int32_t aboveHeight = MediaPrefs::MorphOSSkipLoopFilterAboveHeight();
  if (skipLoopFilter == 0 && aboveHeight > 0 &&
      std::min(mInfo.mImage.width, mInfo.mImage.height) > aboveHeight) {
    skipLoopFilter = AVDISCARD_NONKEY;
  }
#endif
  if (skipLoopFilter != 0) {
    mCodecContext->skip_loop_filter = static_cast<AVDiscard>(skipLoopFilter);
  }

  // FFmpeg will call back to this to negotiate a video pixel format.
  mCodecContext->get_format = ChoosePixelFormat;

#ifdef XP_MORPHOS
  // MP4/MSE H.264 feeds complete AVCC access units (valid avcC extradata), so
  // av_parser_parse2() would only re-scan and RBSP-parse every frame for
  // nothing. Keep the parser for Annex-B and non-H.264 codecs (VP8/VP9).
  const bool skipParser =
    mCodecID == AV_CODEC_ID_H264 && mExtraData &&
    mExtraData->Length() >= 7 && (*mExtraData)[0] == 1;
  if (!skipParser)
#endif
  {
    mCodecParser = mLib->av_parser_init(mCodecID);
    if (mCodecParser) {
      mCodecParser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
    }
  }
}

#ifdef XP_MORPHOS
// media.morphos.skip-nonref-above-fps: is a sample of this duration (us) from
// a stream above aMaxFps + 1 frames/s?  d * (max + 1) < 1000000 without the
// multiplication, which a crafted duration could overflow.  30 fps samples
// (33333 us, 33367 us at 29.97) are never at or below 999999 / 31 = 32258.
static bool
MorphOSAboveFps(int64_t aDuration, int32_t aMaxFps)
{
  return aMaxFps > 0 && aDuration > 0 &&
         aDuration <= 999999 / (int64_t(aMaxFps) + 1);
}

// True when an AVCC sample (NAL units behind aLengthSize-byte big-endian
// lengths) has at least one slice NAL (type 1 or 5) and every one of them has
// nal_ref_idc 0: FFmpeg's H.264 decoder then skips all of them under
// AVDISCARD_NONREF (decode_nal_units: ref_idc == 0 and not SEI) and the sample
// yields no picture.  Anything malformed answers false.
static bool
MorphOSOnlyNonRefSlices(const uint8_t* aData, size_t aSize, size_t aLengthSize)
{
  bool slice = false;
  while (aSize) {
    if (aSize < aLengthSize) {
      return false;
    }
    size_t length = 0;
    for (size_t i = 0; i < aLengthSize; i++) {
      length = (length << 8) | aData[i];
    }
    aData += aLengthSize;
    aSize -= aLengthSize;
    if (!length || length > aSize) {
      return false;
    }
    uint8_t type = aData[0] & 0x1f;
    if (type == 1 || type == 5) {
      if (aData[0] & 0x60) {
        return false;
      }
      slice = true;
    }
    aData += length;
    aSize -= length;
  }
  return slice;
}
#endif

RefPtr<MediaDataDecoder::DecodePromise>
FFmpegVideoDecoder<LIBAV_VER>::ProcessDecode(MediaRawData* aSample)
{
  DecodedData results;
  bool gotFrame = false;
  MediaResult rv = DoDecode(aSample, &gotFrame, results);
  if (NS_FAILED(rv)) {
    return DecodePromise::CreateAndReject(rv, __func__);
  }
  return DecodePromise::CreateAndResolve(Move(results), __func__);
}

MediaResult
FFmpegVideoDecoder<LIBAV_VER>::DoDecode(MediaRawData* aSample, bool* aGotFrame,
                                            DecodedData& aResults)
{
  uint8_t* inputData = const_cast<uint8_t*>(aSample->Data());
  size_t inputSize = aSample->Size();

#ifdef XP_MORPHOS
  // One e5500 core decodes 720p60 H.264 at ~27 frames/s, so every frame came
  // out late and was dropped. Above the pref's rate the decoder discards the
  // non-reference frames instead (never output; the reference chain stays
  // intact), roughly halving the work. The rate comes from the sample's own
  // duration: the container's (MP4 trun/tfhd, as MoofParser turns them into
  // composition ranges), since VideoInfo carries no frame rate. Decided per
  // sample, so a stream switch or the pref follows at once.
  //
  // MFR counts every sample in (mSizeOfQueue, mNumSamplesInput) and only an
  // output takes it out again; a sample whose slices are all discarded never
  // yields one, and the next skip-to-keyframe would report every such sample
  // as dropped. So it yields a NullData, which MFR counts as an output and
  // drops before the sink. The NAL length size is avcC's lengthSizeMinusOne
  // (byte 4) + 1; FFmpeg is fed AVCC (kNeedAVCC) with this avcC as extradata.
  bool nullOutput = false;
  if (mCodecID == AV_CODEC_ID_H264) {
    const int32_t nonRefAboveH = MediaPrefs::MorphOSSkipNonRefAboveHeight();
    const bool aboveHeight = nonRefAboveH > 0 &&
      std::min(mInfo.mImage.width, mInfo.mImage.height) > nonRefAboveH;
    const bool aboveFps = aSample->mDuration > 0 &&
      MorphOSAboveFps(aSample->mDuration,
                      MediaPrefs::MorphOSSkipNonRefAboveFps());
    const bool skip = aboveHeight || aboveFps;
    mCodecContext->skip_frame = skip ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
    nullOutput = skip && mExtraData && mExtraData->Length() >= 7 &&
                 (*mExtraData)[0] == 1 &&
                 MorphOSOnlyNonRefSlices(inputData, inputSize,
                                         ((*mExtraData)[4] & 3) + 1);
  }
  auto nullData = MakeScopeExit([&]() {
    if (nullOutput) {
      aResults.AppendElement(new NullData(aSample->mOffset, aSample->mTime,
                                          aSample->mDuration));
    }
  });
#endif

  if (mCodecParser && inputSize) {
    while (inputSize) {
      uint8_t* data = inputData;
      int size = inputSize;
      int len = mLib->av_parser_parse2(mCodecParser, mCodecContext, &data, &size,
                                       inputData, inputSize,
                                       aSample->mTime, aSample->mTimecode,
                                       aSample->mOffset);
      if (size_t(len) > inputSize) {
        return NS_ERROR_DOM_MEDIA_DECODE_ERR;
      }
      inputData += len;
      inputSize -= len;
      if (size) {
        bool gotFrame = false;
        MediaResult rv = DoDecode(aSample, data, size, &gotFrame, aResults);
        if (NS_FAILED(rv)) {
          return rv;
        }
        if (gotFrame && aGotFrame) {
          *aGotFrame = true;
        }
      }
    }
    return NS_OK;
  }
  return DoDecode(aSample, inputData, inputSize, aGotFrame, aResults);
}

static int64_t GetFramePts(AVFrame* aFrame) {
#if LIBAVCODEC_VERSION_MAJOR == 58
  return aFrame->pkt_pts;
#else
  return aFrame->pts;
#endif
}

MediaResult
FFmpegVideoDecoder<LIBAV_VER>::DoDecode(MediaRawData* aSample,
                                        uint8_t* aData, int aSize,
                                        bool* aGotFrame, DecodedData& aResults)
{
  AVPacket* packet;

#if LIBAVCODEC_VERSION_MAJOR >= 61
  packet = mLib->av_packet_alloc();
  auto raii = MakeScopeExit([&]() {
    mLib->av_packet_free(&packet);
  });
#else
  AVPacket packet_mem;
  packet = &packet_mem;
  mLib->av_init_packet(packet);
#endif

  packet->data = aData;
  packet->size = aSize;
  packet->dts = mLastInputDts = aSample->mTimecode;
  packet->pts = aSample->mTime;
  packet->flags = aSample->mKeyframe ? AV_PKT_FLAG_KEY : 0;
  packet->pos = aSample->mOffset;

  packet->duration = aSample->mDuration;
  int res = mLib->avcodec_send_packet(mCodecContext, packet);
  if (res == AVERROR_EOF && !aData && !aSize) {
    return NS_ERROR_DOM_MEDIA_END_OF_STREAM;
  }
  if (res < 0) {
    // In theory, avcodec_send_packet could sent -EAGAIN should its internal
    // buffers be full. In practice this can't happen as we only feed one frame
    // at a time, and we immediately call avcodec_receive_frame right after.
    FFMPEG_LOG("avcodec_send_packet error: %d", res);
    return MediaResult(NS_ERROR_DOM_MEDIA_DECODE_ERR,
                       RESULT_DETAIL("avcodec_send_packet error: %d", res));
  }

  if (aGotFrame) {
    *aGotFrame = false;
  }
  do {
    if (!PrepareFrame()) {
      NS_WARNING("FFmpeg h264 decoder failed to allocate frame.");
      return MediaResult(NS_ERROR_OUT_OF_MEMORY, __func__);
    }
    res = mLib->avcodec_receive_frame(mCodecContext, mFrame);
    if (res == int(AVERROR_EOF)) {
      return NS_ERROR_DOM_MEDIA_END_OF_STREAM;
    }
    if (res == AVERROR(EAGAIN)) {
      return NS_OK;
    }
    if (res < 0) {
      FFMPEG_LOG("avcodec_receive_frame error: %d", res);
      return MediaResult(NS_ERROR_DOM_MEDIA_DECODE_ERR,
                         RESULT_DETAIL("avcodec_receive_frame error: %d", res));
    }
    MediaResult rv = CreateImage(mFrame->pkt_pos, GetFramePts(mFrame),
                                 Duration(mFrame), aResults);
    if (NS_FAILED(rv)) {
      return rv;
    }
    if (aGotFrame) {
      *aGotFrame = true;
    }
  } while (true);
}

#ifdef XP_MORPHOS
namespace {

// Zero-copy PlanarYCbCrImage backed directly by a moved refcounted AVFrame.
// Stores the static av_frame_free function pointer rather than FFmpegLibWrapper*
// so the image can safely outlive the decoder.
class FFmpegAVFrameImage final : public PlanarYCbCrImage
{
public:
  FFmpegAVFrameImage(AVFrame* aFrame, void (*aFrameFree)(AVFrame**),
                     uint32_t aBufferSize)
    : mAVFrame(aFrame)
    , mFrameFree(aFrameFree)
  {
    mBufferSize = aBufferSize;
  }

  ~FFmpegAVFrameImage() override
  {
    if (mAVFrame && mFrameFree) {
      mFrameFree(&mAVFrame);
    }
  }

  bool CopyData(const Data& aData) override
  {
    return false;
  }

  uint8_t* AllocateAndGetNewBuffer(uint32_t aSize) override
  {
    return nullptr;
  }

  already_AddRefed<gfx::SourceSurface> GetAsSourceSurface() override
  {
    if (!IsValid()) {
      return nullptr;
    }
    return PlanarYCbCrImage::GetAsSourceSurface();
  }

  size_t SizeOfExcludingThis(MallocSizeOf aMallocSizeOf) const override
  {
    return mBufferSize;
  }

private:
  AVFrame* mAVFrame;
  void (*mFrameFree)(AVFrame**);
};

static bool
ValidateZeroCopyPlane(const VideoData::YCbCrBuffer::Plane& aPlane)
{
  return aPlane.mWidth <= PlanarYCbCrImage::MAX_DIMENSION &&
         aPlane.mHeight <= PlanarYCbCrImage::MAX_DIMENSION &&
         aPlane.mWidth * aPlane.mHeight <
           uint32_t(MAX_VIDEO_WIDTH * MAX_VIDEO_HEIGHT) &&
         aPlane.mStride > 0 && aPlane.mWidth <= aPlane.mStride;
}

} // namespace
#endif

MediaResult
FFmpegVideoDecoder<LIBAV_VER>::CreateImage(int64_t aOffset, int64_t aPts,
                                           int64_t aDuration, DecodedData& aResults)
{
  FFMPEG_LOG("Got one frame output with pts=%lld dts=%lld duration=%lld",
              aPts, mFrame->pkt_dts, aDuration);

  VideoData::YCbCrBuffer b;
  b.mPlanes[0].mData = mFrame->data[0];
  b.mPlanes[1].mData = mFrame->data[1];
  b.mPlanes[2].mData = mFrame->data[2];

  b.mPlanes[0].mStride = mFrame->linesize[0];
  b.mPlanes[1].mStride = mFrame->linesize[1];
  b.mPlanes[2].mStride = mFrame->linesize[2];

  b.mPlanes[0].mOffset = b.mPlanes[0].mSkip = 0;
  b.mPlanes[1].mOffset = b.mPlanes[1].mSkip = 0;
  b.mPlanes[2].mOffset = b.mPlanes[2].mSkip = 0;

  b.mPlanes[0].mWidth = mFrame->width;
  b.mPlanes[0].mHeight = mFrame->height;
  if (mCodecContext->pix_fmt == AV_PIX_FMT_YUV444P ||
      mCodecContext->pix_fmt == AV_PIX_FMT_GBRP) {
    b.mPlanes[1].mWidth = b.mPlanes[2].mWidth = mFrame->width;
    b.mPlanes[1].mHeight = b.mPlanes[2].mHeight = mFrame->height;
  } else {
    b.mPlanes[1].mWidth = b.mPlanes[2].mWidth = (mFrame->width + 1) >> 1;
    b.mPlanes[1].mHeight = b.mPlanes[2].mHeight = (mFrame->height + 1) >> 1;
  }

  AVColorSpace colorSpace = AVCOL_SPC_UNSPECIFIED;
#if LIBAVCODEC_VERSION_MAJOR == 58
  if (mLib->av_frame_get_colorspace) {
    colorSpace = (AVColorSpace)mLib->av_frame_get_colorspace(mFrame);
  }
#else
  colorSpace = mFrame->colorspace;
#endif
  switch (colorSpace) {
    case AVCOL_SPC_BT709:
      b.mYUVColorSpace = YUVColorSpace::BT709;
      break;
    case AVCOL_SPC_SMPTE170M:
    case AVCOL_SPC_BT470BG:
      b.mYUVColorSpace = YUVColorSpace::BT601;
      break;
    case AVCOL_SPC_RGB:
      b.mYUVColorSpace = YUVColorSpace::IDENTITY;
      break;
    default:
      break;
  }

  AVColorRange range = AVCOL_RANGE_UNSPECIFIED;
#if LIBAVCODEC_VERSION_MAJOR == 58
  if (mLib->av_frame_get_color_range) {
	range = (AVColorRange)mLib->av_frame_get_color_range(mFrame);
  }
#else
  range = mFrame->color_range;
#endif
  b.mColorRange = range == AVCOL_RANGE_JPEG ? ColorRange::FULL : ColorRange::LIMITED;

  const gfx::IntRect picture =
    mInfo.ScaledImageRect(mFrame->width, mFrame->height);

#ifdef XP_MORPHOS
  const bool zeroCopyPixFmt =
    mCodecContext->pix_fmt == AV_PIX_FMT_YUV420P ||
    mCodecContext->pix_fmt == AV_PIX_FMT_YUVJ420P ||
    mCodecContext->pix_fmt == AV_PIX_FMT_YUV444P;
  if (mImageContainer && zeroCopyPixFmt &&
      mLib->av_frame_move_ref && mLib->av_frame_alloc && mLib->av_frame_free &&
      mFrame->buf[0] &&
      mFrame->data[0] && mFrame->data[1] && mFrame->data[2] &&
      mFrame->width > 0 && mFrame->height > 0 &&
      mFrame->linesize[0] > 0 && mFrame->linesize[1] > 0 &&
      mFrame->linesize[1] == mFrame->linesize[2] &&
      picture.width > 0 && picture.height > 0 &&
      picture.x >= 0 && picture.y >= 0 &&
      ValidateZeroCopyPlane(b.mPlanes[0]) &&
      ValidateZeroCopyPlane(b.mPlanes[1]) &&
      ValidateZeroCopyPlane(b.mPlanes[2])) {
    CheckedUint32 xLimit = CheckedUint32(picture.x) + picture.width;
    CheckedUint32 yLimit = CheckedUint32(picture.y) + picture.height;
    CheckedUint32 bufferSize =
      CheckedUint32(b.mPlanes[1].mStride) * b.mPlanes[1].mHeight * 2 +
      CheckedUint32(b.mPlanes[0].mStride) * b.mPlanes[0].mHeight;
    if (xLimit.isValid() && xLimit.value() <= b.mPlanes[0].mStride &&
        yLimit.isValid() && yLimit.value() <= b.mPlanes[0].mHeight &&
        bufferSize.isValid() && bufferSize.value() > 0) {
      if (AVFrame* owned = mLib->av_frame_alloc()) {
        const bool keyframe = !!mFrame->key_frame;
        mLib->av_frame_move_ref(owned, mFrame);
        RefPtr<FFmpegAVFrameImage> avImage =
          new FFmpegAVFrameImage(owned, mLib->av_frame_free,
                                 bufferSize.value());
        if (!VideoData::SetVideoDataToImage(avImage, mInfo, b, picture,
                                            /* aCopyData = */ false)) {
          return MediaResult(NS_ERROR_OUT_OF_MEMORY,
                             RESULT_DETAIL("image allocation error"));
        }
        RefPtr<Image> baseImage(avImage);
        RefPtr<VideoData> v =
          VideoData::CreateFromImage(mInfo, aOffset, aPts, aDuration,
                                     baseImage, keyframe, -1, picture);
        if (!v) {
          return MediaResult(NS_ERROR_OUT_OF_MEMORY,
                             RESULT_DETAIL("image allocation error"));
        }
        aResults.AppendElement(Move(v));
        return NS_OK;
      }
    }
  }
#endif

  RefPtr<VideoData> v =
    VideoData::CreateAndCopyData(mInfo,
                                  mImageContainer,
                                  aOffset,
                                  aPts,
                                  aDuration,
                                  b,
                                  !!mFrame->key_frame,
                                  -1,
                                  picture,
                                  mImageAllocator);

  if (!v) {
    return MediaResult(NS_ERROR_OUT_OF_MEMORY,
                       RESULT_DETAIL("image allocation error"));
  }
  aResults.AppendElement(Move(v));
  return NS_OK;
}

RefPtr<MediaDataDecoder::DecodePromise>
FFmpegVideoDecoder<LIBAV_VER>::ProcessDrain()
{
  DecodedData results;
  if (mDrainComplete) {
    return DecodePromise::CreateAndResolve(Move(results), __func__);
  }
  RefPtr<MediaRawData> empty = new MediaRawData;
  empty->mTimecode = mLastInputDts;
  bool gotFrame = false;
  // Bypass the parser: an empty codec packet starts draining delayed frames.
  MediaResult rv = DoDecode(empty, nullptr, 0, &gotFrame, results);
  if (rv == NS_ERROR_DOM_MEDIA_END_OF_STREAM) {
    mDrainComplete = true;
  } else if (NS_FAILED(rv)) {
    return DecodePromise::CreateAndReject(rv, __func__);
  }
  return DecodePromise::CreateAndResolve(Move(results), __func__);
}

RefPtr<MediaDataDecoder::FlushPromise>
FFmpegVideoDecoder<LIBAV_VER>::ProcessFlush()
{
  mPtsContext.Reset();
  mDurationMap.Clear();
  mDrainComplete = false;
  return FFmpegDataDecoder::ProcessFlush();
}

FFmpegVideoDecoder<LIBAV_VER>::~FFmpegVideoDecoder()
{
  MOZ_COUNT_DTOR(FFmpegVideoDecoder);
  if (mCodecParser) {
    mLib->av_parser_close(mCodecParser);
    mCodecParser = nullptr;
  }
}

AVCodecID
FFmpegVideoDecoder<LIBAV_VER>::GetCodecId(const nsACString& aMimeType)
{
  if (MP4Decoder::IsH264(aMimeType)) {
    return AV_CODEC_ID_H264;
  }

  if (aMimeType.EqualsLiteral("video/x-vnd.on2.vp6")) {
    return AV_CODEC_ID_VP6F;
  }

  if (VPXDecoder::IsVP8(aMimeType)) {
    return AV_CODEC_ID_VP8;
  }

  if (VPXDecoder::IsVP9(aMimeType)) {
    return AV_CODEC_ID_VP9;
  }

  return AV_CODEC_ID_NONE;
}

} // namespace mozilla
