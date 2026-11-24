/* Link with production MorphOSCompat.o and -noixemul -pthread.
 * Usage: diagnostic-shutdown-probe PROGDIR:diagnostic-shutdown.txt
 * The caller should also verify that this program returns to its shell. */
#include "../MorphOSCompat.h"
#include <stdio.h>
#include <sys/time.h>
#include <unistd.h>
#include <exec/ports.h>
#include <exec/tasks.h>
#include <clib/exec_protos.h>
#include <utility/tagitem.h>
#include <pthread.h>

extern void MorphOSStopWatchdog(void);

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static struct Task* childTask;
static int childReady, releaseChild;

static void* child(void* unused)
{
  (void)unused;
  pthread_mutex_lock(&lock);
  childTask = FindTask(NULL);
  childReady = 1;
  pthread_cond_signal(&changed);
  while (!releaseChild) pthread_cond_wait(&changed, &lock);
  pthread_mutex_unlock(&lock);
  return NULL;
}

int main(int argc, char** argv)
{
  struct Task* me = FindTask(NULL);
  struct MsgPort *previous = NULL, *during = NULL, *after = NULL;
  struct timeval before, stopped;
  FILE* output = fopen(argc > 1 ? argv[1] : "PROGDIR:diagnostic-shutdown.txt", "w");
  int cycle, passed = 1;
  if (!output) return 2;
  NewGetTaskAttrs(me, &previous, sizeof(previous), TASKINFOTYPE_TRAPMSGPORT,
                  TAG_DONE);
  for (cycle = 0; cycle < 2; cycle++) {
    pthread_t childThread;
    struct MsgPort *childBefore = NULL, *childAfter = NULL;
    long elapsed;
    MorphOSStartWatchdog();
    NewGetTaskAttrs(me, &during, sizeof(during), TASKINFOTYPE_TRAPMSGPORT,
                    TAG_DONE);
    if (!during || during == previous || during->mp_SigTask == me) passed = 0;
    childReady = releaseChild = 0;
    if (pthread_create(&childThread, NULL, child, NULL)) {
      MorphOSStopWatchdog(); fclose(output); return 1;
    }
    pthread_mutex_lock(&lock);
    while (!childReady) pthread_cond_wait(&changed, &lock);
    pthread_mutex_unlock(&lock);
    Forbid();
    NewGetTaskAttrs(childTask, &childBefore, sizeof(childBefore),
                    TASKINFOTYPE_TRAPMSGPORT, TAG_DONE);
    Permit();
    usleep(50000);
    gettimeofday(&before, NULL);
    MorphOSStopWatchdog();
    gettimeofday(&stopped, NULL);
    elapsed = (long)((stopped.tv_sec - before.tv_sec) * 1000 +
                    (stopped.tv_usec - before.tv_usec) / 1000);
    NewGetTaskAttrs(me, &after, sizeof(after), TASKINFOTYPE_TRAPMSGPORT,
                    TAG_DONE);
    Forbid();
    NewGetTaskAttrs(childTask, &childAfter, sizeof(childAfter),
                    TASKINFOTYPE_TRAPMSGPORT, TAG_DONE);
    Permit();
    if (after != previous || elapsed > 1000) passed = 0;
    if (childAfter != (childBefore == during ? previous : childBefore)) passed = 0;
    pthread_mutex_lock(&lock);
    releaseChild = 1;
    pthread_cond_signal(&changed);
    pthread_mutex_unlock(&lock);
    if (pthread_join(childThread, NULL)) passed = 0;
    fprintf(output, "cycle=%d restored=%d childInherited=%d childRestored=%d stopMS=%ld\n",
            cycle, after == previous, childBefore == during,
            childAfter == previous, elapsed);
  }
  fprintf(output, "MORPHOS-DIAGNOSTIC-SHUTDOWN:%s returning=1\n", passed ? "PASS" : "FAIL");
  fclose(output);
  return passed ? 0 : 1;
}
