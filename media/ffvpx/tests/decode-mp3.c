/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* Packet boundaries use FFmpeg's existing MPEG header helper. */
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "libavcodec/avcodec.h"
#include "libavcodec/mpegaudiodecheader.h"
#include "libavutil/error.h"
#include "libavutil/intreadwrite.h"
#include "libavutil/mem.h"
#include "libavutil/samplefmt.h"

#ifdef __MORPHOS__
unsigned long __stack = 1024 * 1024;
#endif

#define CHECK(c) do { \
    if (!(c)) { \
        fprintf(stderr, "FAIL line=%d: %s\n", __LINE__, #c); \
        return 1; \
    } \
} while (0)

static int receive(AVCodecContext *ctx, AVFrame *frame, long *frames,
                   long long *samples, double *energy)
{
    int result;
    while ((result = avcodec_receive_frame(ctx, frame)) == 0) {
        int channels = frame->ch_layout.nb_channels;
        CHECK(frame->nb_samples > 0 && frame->nb_samples <= 1152);
        CHECK(channels >= 1 && channels <= 2);
        CHECK(frame->sample_rate >= 8000 && frame->sample_rate <= 48000);
        CHECK(frame->format == AV_SAMPLE_FMT_FLTP ||
              frame->format == AV_SAMPLE_FMT_FLT);
        for (int n = 0; n < frame->nb_samples; n++) {
            for (int c = 0; c < channels; c++) {
                int planar = frame->format == AV_SAMPLE_FMT_FLTP;
                const float *data = (const float *)frame->extended_data[planar ? c : 0];
                float value = data[planar ? n : n * channels + c];
                CHECK(isfinite(value));
                *energy += (double)value * value;
            }
        }
        (*frames)++;
        *samples += frame->nb_samples;
        av_frame_unref(frame);
    }
    CHECK(result == AVERROR(EAGAIN) || result == AVERROR_EOF);
    return result;
}

static int decode(const char *path)
{
    FILE *file = fopen(path, "rb");
    CHECK(file);
    CHECK(fseek(file, 0, SEEK_END) == 0);
    long length = ftell(file);
    CHECK(length > 0 && length < 20000000);
    CHECK(fseek(file, 0, SEEK_SET) == 0);
    uint8_t *data = av_mallocz(length + AV_INPUT_BUFFER_PADDING_SIZE);
    CHECK(data);
    CHECK(fread(data, 1, length, file) == (size_t)length);
    CHECK(fclose(file) == 0);

    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_MP3);
    CHECK(codec && strcmp(codec->name, "mp3float") == 0);
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    CHECK(ctx);
    ctx->thread_count = 1;
    ctx->request_sample_fmt = AV_SAMPLE_FMT_FLT;
    CHECK(avcodec_open2(ctx, codec, NULL) == 0);
    AVFrame *frame = av_frame_alloc();
    AVPacket *packet = av_packet_alloc();
    CHECK(frame && packet);

    long frames = 0, packets = 0;
    long long samples = 0;
    double energy = 0;
    size_t first = 0, first_size = 0;
    for (size_t pos = 0; pos + 4 <= (size_t)length;) {
        int rate, channels, frame_samples, bitrate;
        enum AVCodecID id = AV_CODEC_ID_NONE;
        int bytes = ff_mpa_decode_header(AV_RB32(data + pos), &rate, &channels,
                                         &frame_samples, &bitrate, &id);
        if (bytes <= 0 || id != AV_CODEC_ID_MP3 ||
            (size_t)bytes > (size_t)length - pos) {
            pos++;
            continue;
        }
        if (!packets) {
            first = pos;
            first_size = bytes;
        }
        CHECK(av_new_packet(packet, bytes) == 0);
        memcpy(packet->data, data + pos, bytes);
        CHECK(avcodec_send_packet(ctx, packet) == 0);
        CHECK(receive(ctx, frame, &frames, &samples, &energy) == AVERROR(EAGAIN));
        av_packet_unref(packet);
        pos += bytes;
        packets++;
    }
    CHECK(packets >= 3 && frames >= 3 && samples > 0);
    CHECK(isfinite(energy) && energy > 0);
    CHECK(avcodec_send_packet(ctx, NULL) == 0);
    CHECK(receive(ctx, frame, &frames, &samples, &energy) == AVERROR_EOF);

    avcodec_flush_buffers(ctx);
    long before = frames;
    CHECK(av_new_packet(packet, first_size) == 0);
    memcpy(packet->data, data + first, first_size);
    CHECK(avcodec_send_packet(ctx, packet) == 0);
    CHECK(receive(ctx, frame, &frames, &samples, &energy) == AVERROR(EAGAIN));
    CHECK(frames > before);
    printf("MP3_COMPONENT_PASS file=%s codec=%s packets=%ld frames=%ld samples=%lld\n",
           path, codec->name, packets, frames, samples);
    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&ctx);
    av_free(data);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s fixture.mp3 [...]\n", argv[0]);
        return 2;
    }
    for (int i = 1; i < argc; i++) {
        if (decode(argv[i]))
            return 1;
    }
    return 0;
}
