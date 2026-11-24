/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_MorphOSPumpWake_h
#define mozilla_MorphOSPumpWake_h

#if defined(XP_MORPHOS)
#ifdef __cplusplus
extern "C" {
#endif

/* MessagePumpLibevent owns a separate wake signal for each active Run.
 * Enter/Leave run on its owner task; Signal is safe from any posting task.
 * The callback runs only from select() on the owner, to break libevent's
 * inner loop. Save previous per Run invocation, including nested runs. */
typedef struct MorphOSPumpWake MorphOSPumpWake;
MorphOSPumpWake* MorphOSPumpWakeCreate(void (*callback)(void*), void* context);
int MorphOSPumpWakeEnter(MorphOSPumpWake* wake, MorphOSPumpWake** previous);
int MorphOSPumpWakeLeave(MorphOSPumpWake* wake, MorphOSPumpWake* previous);
void MorphOSPumpWakeSignal(MorphOSPumpWake* wake);
int MorphOSPumpWakeDestroy(MorphOSPumpWake* wake);

#ifdef __cplusplus
}
#endif
#endif /* XP_MORPHOS */
#endif /* mozilla_MorphOSPumpWake_h */
