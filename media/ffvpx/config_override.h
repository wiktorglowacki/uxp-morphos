// This file contains overrides for config.h, that can be platform-specific.

#undef CONFIG_FFT
#undef CONFIG_RDFT
#define CONFIG_FFT 1
#define CONFIG_RDFT 0

#ifdef XP_MORPHOS
// Use the bundled FFmpeg audio decoder where no system libavcodec is available.
// This file is included after both architecture and codec configuration headers.
#ifdef CONFIG_MP3FLOAT_DECODER
#undef CONFIG_MP3FLOAT_DECODER
#define CONFIG_MP3FLOAT_DECODER 1
#endif
#ifdef CONFIG_MPEGAUDIO
#undef CONFIG_MPEGAUDIO
#undef CONFIG_MPEGAUDIODSP
#undef CONFIG_MPEGAUDIOHEADER
#define CONFIG_MPEGAUDIO 1
#define CONFIG_MPEGAUDIODSP 1
#define CONFIG_MPEGAUDIOHEADER 1
#endif
#endif

#ifdef XP_MORPHOS
// Native MorphOS links the matching bundled software decoders statically.
// These overrides follow n6.1.2 configure selects, including H.264 recovery.
#ifdef CONFIG_AAC_DECODER
#undef CONFIG_AAC_DECODER
#define CONFIG_AAC_DECODER 1
#endif
#ifdef CONFIG_AAC_PARSER
#undef CONFIG_AAC_PARSER
#define CONFIG_AAC_PARSER 1
#endif
#ifdef CONFIG_ADTS_HEADER
#undef CONFIG_ADTS_HEADER
#define CONFIG_ADTS_HEADER 1
#endif
#ifdef CONFIG_ATSC_A53
#undef CONFIG_ATSC_A53
#define CONFIG_ATSC_A53 1
#endif
#ifdef CONFIG_CABAC
#undef CONFIG_CABAC
#define CONFIG_CABAC 1
#endif
#ifdef CONFIG_ERROR_RESILIENCE
#undef CONFIG_ERROR_RESILIENCE
#define CONFIG_ERROR_RESILIENCE 1
#endif
#ifdef CONFIG_GOLOMB
#undef CONFIG_GOLOMB
#define CONFIG_GOLOMB 1
#endif
#ifdef CONFIG_H264_DECODER
#undef CONFIG_H264_DECODER
#define CONFIG_H264_DECODER 1
#endif
#ifdef CONFIG_H264_PARSER
#undef CONFIG_H264_PARSER
#define CONFIG_H264_PARSER 1
#endif
#ifdef CONFIG_H264_SEI
#undef CONFIG_H264_SEI
#define CONFIG_H264_SEI 1
#endif
#ifdef CONFIG_H264CHROMA
#undef CONFIG_H264CHROMA
#define CONFIG_H264CHROMA 1
#endif
#ifdef CONFIG_H264DSP
#undef CONFIG_H264DSP
#define CONFIG_H264DSP 1
#endif
#ifdef CONFIG_H264PARSE
#undef CONFIG_H264PARSE
#define CONFIG_H264PARSE 1
#endif
#ifdef CONFIG_H264PRED
#undef CONFIG_H264PRED
#define CONFIG_H264PRED 1
#endif
#ifdef CONFIG_H264QPEL
#undef CONFIG_H264QPEL
#define CONFIG_H264QPEL 1
#endif
#ifdef CONFIG_IDCTDSP
#undef CONFIG_IDCTDSP
#define CONFIG_IDCTDSP 1
#endif
#ifdef CONFIG_ME_CMP
#undef CONFIG_ME_CMP
#define CONFIG_ME_CMP 1
#endif
#ifdef CONFIG_MPEG4AUDIO
#undef CONFIG_MPEG4AUDIO
#define CONFIG_MPEG4AUDIO 1
#endif
#ifdef CONFIG_SINEWIN
#undef CONFIG_SINEWIN
#define CONFIG_SINEWIN 1
#endif
#ifdef CONFIG_STARTCODE
#undef CONFIG_STARTCODE
#define CONFIG_STARTCODE 1
#endif
#ifdef CONFIG_VIDEODSP
#undef CONFIG_VIDEODSP
#define CONFIG_VIDEODSP 1
#endif
#endif

#ifdef XP_MORPHOS
// The inherited component config predates the optional Vulkan H.264 backend.
#ifndef CONFIG_H264_VULKAN_HWACCEL
#define CONFIG_H264_VULKAN_HWACCEL 0
#endif
#endif
