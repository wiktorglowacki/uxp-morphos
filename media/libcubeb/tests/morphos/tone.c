/* Native MorphOS cubeb/AHI smoke test: real samples and a complete lifecycle. */
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "cubeb/cubeb.h"

struct tone {
  pthread_mutex_t mutex;
  pthread_cond_t condition;
  uint32_t rate, channels;
  cubeb_sample_format format;
  uint64_t generated, remaining;
  unsigned drained, errors, callbacks;
};

static long data(cubeb_stream * stream, void * user, void const * input,
                 void * output, long frames)
{
  struct tone * tone = user;
  long count, i;
  uint32_t channel;
  (void)stream;
  (void)input;
  pthread_mutex_lock(&tone->mutex);
  count = tone->remaining < (uint64_t)frames ? tone->remaining : (uint64_t)frames;
  ++tone->callbacks;
  for (i = 0; i < count; ++i) {
    float value = .25f * sin(6.283185307179586 * 440 *
                             (tone->generated + i) / tone->rate);
    for (channel = 0; channel < tone->channels; ++channel) {
      size_t index = i * tone->channels + channel;
      if (tone->format == CUBEB_SAMPLE_FLOAT32NE)
        ((float *)output)[index] = value;
      else
        ((int16_t *)output)[index] = value * 32768;
    }
  }
  tone->generated += count;
  tone->remaining -= count;
  pthread_mutex_unlock(&tone->mutex);
  return count;
}

static void state(cubeb_stream * stream, void * user, cubeb_state state)
{
  struct tone * tone = user;
  (void)stream;
  pthread_mutex_lock(&tone->mutex);
  if (state == CUBEB_STATE_DRAINED) ++tone->drained;
  if (state == CUBEB_STATE_ERROR) ++tone->errors;
  pthread_cond_broadcast(&tone->condition);
  pthread_mutex_unlock(&tone->mutex);
}

static int drained(struct tone * tone, unsigned target)
{
  struct timespec deadline;
  int result = 0;
  clock_gettime(CLOCK_REALTIME, &deadline);
  deadline.tv_sec += 15;
  pthread_mutex_lock(&tone->mutex);
  while (tone->drained < target && !tone->errors && !result)
    result = pthread_cond_timedwait(&tone->condition, &tone->mutex, &deadline);
  result = result || tone->errors;
  pthread_mutex_unlock(&tone->mutex);
  return result;
}

#define CHECK(expr) do { if (!(expr)) { \
  printf("CUBEB-AHI-PROBE:FAIL line=%d expression=%s\n", __LINE__, #expr); \
  goto cleanup; } } while (0)

int main(void)
{
  cubeb * context = NULL;
  cubeb_stream * stream = NULL;
  cubeb_stream_params params;
  struct tone tone = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER,
                       0, 2, CUBEB_SAMPLE_FLOAT32NE, 0, 0, 0, 0, 0 };
  uint32_t latency;
  uint64_t position;
  unsigned callbacks;
  int result = 1;
  CHECK(cubeb_init(&context, "MorphOS AHI probe") == CUBEB_OK);
  CHECK(!strcmp(cubeb_get_backend_id(context), "ahi"));
  CHECK(cubeb_get_preferred_sample_rate(context, &tone.rate) == CUBEB_OK);
  printf("CUBEB-AHI-PROBE:START backend=ahi rate=%lu\n", (unsigned long)tone.rate);
  fflush(stdout);
  params.format = tone.format;
  params.rate = tone.rate;
  params.channels = tone.channels;
  CHECK(cubeb_get_min_latency(context, params, &latency) == CUBEB_OK);
  CHECK(cubeb_stream_init(context, &stream, "float stereo", NULL, NULL, NULL,
                         &params, latency, data, state, &tone) == CUBEB_OK);
  tone.remaining = tone.rate * 2;
  CHECK(cubeb_stream_start(stream) == CUBEB_OK);
  CHECK(!drained(&tone, 1));
  CHECK(cubeb_stream_get_position(stream, &position) == CUBEB_OK);
  CHECK(position == tone.rate * 2);
  CHECK(cubeb_stream_stop(stream) == CUBEB_OK);
  CHECK(cubeb_stream_set_volume(stream, .25f) == CUBEB_OK);
  tone.remaining = tone.rate;
  CHECK(cubeb_stream_start(stream) == CUBEB_OK);
  CHECK(!drained(&tone, 2));
  CHECK(cubeb_stream_get_position(stream, &position) == CUBEB_OK);
  CHECK(position == tone.rate * 3);
  CHECK(cubeb_stream_stop(stream) == CUBEB_OK);
  cubeb_stream_destroy(stream);
  stream = NULL;
  printf("CUBEB-AHI-PROBE:FLOAT-DRAIN frames=%lu restarts=1\n", (unsigned long)position);

  tone.format = params.format = CUBEB_SAMPLE_S16NE;
  tone.channels = params.channels = 1;
  tone.remaining = tone.rate / 2;
  CHECK(cubeb_stream_init(context, &stream, "s16 mono", NULL, NULL, NULL,
                         &params, latency, data, state, &tone) == CUBEB_OK);
  CHECK(cubeb_stream_start(stream) == CUBEB_OK);
  CHECK(!drained(&tone, 3));
  CHECK(cubeb_stream_get_position(stream, &position) == CUBEB_OK);
  CHECK(position == tone.rate / 2);
  CHECK(cubeb_stream_stop(stream) == CUBEB_OK);
  tone.remaining = tone.rate;
  CHECK(cubeb_stream_start(stream) == CUBEB_OK);
  usleep(50000);
  CHECK(cubeb_stream_stop(stream) == CUBEB_OK);
  callbacks = tone.callbacks;
  usleep(20000);
  CHECK(callbacks == tone.callbacks);
  result = 0;
cleanup:
  if (stream) {
    cubeb_stream_stop(stream);
    cubeb_stream_destroy(stream);
  }
  if (context) cubeb_destroy(context);
  pthread_cond_destroy(&tone.condition);
  pthread_mutex_destroy(&tone.mutex);
  if (!result) puts("CUBEB-AHI-PROBE:PASS float-stereo s16-mono volume drain restart stop destroy");
  fflush(stdout);
  return result;
}
