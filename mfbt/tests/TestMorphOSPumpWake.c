/* Link with the production MorphOSCompat.o and -noixemul -pthread.
 * Usage: pump-wake-probe PROGDIR:pump-wake.txt
 * The owner pthread deliberately makes no socket call before select(). */
#ifndef MORPHOS_PORT_NO_SELECT_MACRO
#define MORPHOS_PORT_NO_SELECT_MACRO
#endif
#define __PTHREAD_NOCANCELWRAP
#include "../MorphOSPumpWake.h"
#include <pthread.h>
#include <stdio.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static MorphOSPumpWake* wake;
static int waiting, callbacks, passed = 1;
static long timeoutMS, wakeMS;

static long elapsedMS(struct timeval* before, struct timeval* after)
{
  return (long)((after->tv_sec - before->tv_sec) * 1000 +
                (after->tv_usec - before->tv_usec) / 1000);
}

static void onWake(void* unused)
{
  (void)unused;
  callbacks++;
}

static void* owner(void* unused)
{
  MorphOSPumpWake* previous;
  struct timeval before, after, timeout;
  int result;
  (void)unused;
  if (MorphOSPumpWakeEnter(wake, &previous)) {
    passed = 0;
    pthread_mutex_lock(&lock);
    waiting = 1;
    pthread_cond_signal(&ready);
    pthread_mutex_unlock(&lock);
    return NULL;
  }
  /* Consume the work posted before this thread entered Run. */
  timeout.tv_sec = 0; timeout.tv_usec = 0;
  if (select(0, NULL, NULL, NULL, &timeout) || callbacks != 1) passed = 0;

  /* First native WaitSelect: no socket()/socketpair() was called here. */
  timeout.tv_sec = 0; timeout.tv_usec = 30000;
  gettimeofday(&before, NULL);
  result = select(0, NULL, NULL, NULL, &timeout);
  gettimeofday(&after, NULL);
  timeoutMS = elapsedMS(&before, &after);
  if (result || callbacks != 1 || timeoutMS < 10) passed = 0;

  pthread_mutex_lock(&lock);
  waiting = 1;
  pthread_cond_signal(&ready);
  pthread_mutex_unlock(&lock);
  /* Bounded only so a broken native wake produces a report instead of
   * hanging the probe. A passing wake must beat this deadline comfortably. */
  timeout.tv_sec = 2; timeout.tv_usec = 0;
  gettimeofday(&before, NULL);
  result = select(0, NULL, NULL, NULL, &timeout);
  gettimeofday(&after, NULL);
  wakeMS = elapsedMS(&before, &after);
  if (result || callbacks != 2 || wakeMS < 10 || wakeMS > 1500) passed = 0;
  if (MorphOSPumpWakeLeave(wake, previous)) passed = 0;
  return NULL;
}

int main(int argc, char** argv)
{
  pthread_t thread;
  FILE* output = fopen(argc > 1 ? argv[1] : "PROGDIR:pump-wake.txt", "w");
  if (!output) return 2;
  wake = MorphOSPumpWakeCreate(onWake, NULL);
  if (!wake) { fprintf(output, "FAIL create\n"); fclose(output); return 1; }
  MorphOSPumpWakeSignal(wake);
  if (pthread_create(&thread, NULL, owner, NULL)) {
    fprintf(output, "FAIL pthread_create\n"); fclose(output); return 1;
  }
  pthread_mutex_lock(&lock);
  while (!waiting) pthread_cond_wait(&ready, &lock);
  pthread_mutex_unlock(&lock);
  usleep(50000);
  MorphOSPumpWakeSignal(wake);
  if (pthread_join(thread, NULL)) passed = 0;
  /* Posting after owner exit must not signal that dead task. Destruction
   * here is on the main task, matching a final posting-thread pump ref. */
  MorphOSPumpWakeSignal(wake);
  if (MorphOSPumpWakeDestroy(wake)) passed = 0;
  fprintf(output, "MORPHOS-PUMP-WAKE-NATIVE:%s callbacks=%d timeoutMS=%ld wakeMS=%ld joined=1\n",
          passed ? "PASS" : "FAIL", callbacks, timeoutMS, wakeMS);
  fclose(output);
  return passed ? 0 : 1;
}
