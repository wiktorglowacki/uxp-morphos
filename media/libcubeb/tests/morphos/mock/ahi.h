#ifndef TEST_MORPHOS_AHI_H
#define TEST_MORPHOS_AHI_H
#include <pthread.h>
#include <stdint.h>
#include <stddef.h>
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef int32_t Fixed;
struct Library { int unused; };
struct Task {
  struct { signed char ln_Pri; } tc_Node;
  pthread_t owner;
  pthread_mutex_t mutex;
  pthread_cond_t condition;
  ULONG signals;
};
struct MsgPort { unsigned mp_SigBit; struct Task * task; };
/* Standard request fields keep the real SDK layout's common prefix. */
struct IORequest { struct MsgPort * port; struct Library * io_Device; };
struct IOStdReq {
  struct MsgPort * port;
  struct Library * io_Device;
  unsigned io_Command;
  void * io_Data;
  ULONG io_Length, io_Actual, io_Offset;
};
struct AHIRequest {
  struct IOStdReq ahir_Std;
  unsigned ahir_Version;
  ULONG ahir_Type, ahir_Frequency;
  Fixed ahir_Volume, ahir_Position;
  struct AHIRequest * ahir_Link;
};
struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct AHIAudioCtrl { int unused; };
#define AHINAME "ahi.device"
#define AHI_DEFAULT_UNIT 0
#define AHI_NO_UNIT 255
#define AHI_DEFAULT_ID 0
#define AHI_DEFAULT_FREQ 0
#define AHIA_AudioID 1
#define AHIA_MixFreq 2
#define AHIA_Channels 3
#define AHIA_Sounds 4
#define AHIC_MixFreq_Query 5
#define TAG_DONE 0
#define CMD_WRITE 3
#define AHIST_M16S 1
#define AHIST_S16S 3
struct MsgPort * CreateMsgPort(void);
void DeleteMsgPort(struct MsgPort *);
void * CreateIORequest(struct MsgPort *, size_t);
void DeleteIORequest(struct IORequest *);
int OpenDevice(char const *, ULONG, struct IORequest *, ULONG);
void CloseDevice(struct IORequest *);
struct Task * FindTask(char const *);
signed char SetTaskPri(struct Task *, long);
ULONG Wait(ULONG);
void Signal(struct Task *, ULONG);
void SendIO(struct IORequest *);
struct IORequest * CheckIO(struct IORequest *);
int WaitIO(struct IORequest *);
void AbortIO(struct IORequest *);
struct AHIAudioCtrl * mock_alloc(struct TagItem *, struct Library *);
void mock_free(struct AHIAudioCtrl *, struct Library *);
ULONG mock_control(struct AHIAudioCtrl *, struct TagItem *, struct Library *);
#define AHI_AllocAudioA(tags) mock_alloc(tags, AHI_BASE_NAME)
#define AHI_FreeAudio(ctrl) mock_free(ctrl, AHI_BASE_NAME)
#define AHI_ControlAudioA(ctrl, tags) mock_control(ctrl, tags, AHI_BASE_NAME)
#endif
