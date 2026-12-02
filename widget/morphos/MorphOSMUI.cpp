/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "MorphOSMUI.h"

#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "mozilla/RefPtr.h"
#include "nsNativeCharsetUtils.h"
#include "nsWindow.h"

#ifndef MOZ_APP_UA_VERSION
#define MOZ_APP_UA_VERSION "57.4.3"
#endif

// SDK headers last: exec/types.h defines NULL/TRUE/FALSE and libraries/mui.h
// defines BOOPSI/MUI macros. muimaster.library is opened lazily into our own
// base so libauto's _CSTP_init_MUIMasterBase is never linked in.
#include <exec/types.h>
#include <exec/memory.h>
#include <devices/inputevent.h>
#include <dos/dos.h>
#include <intuition/intuition.h>
#include <intuition/classes.h>
#include <intuition/classusr.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <libraries/gadtools.h>
#include <libraries/iffparse.h>
#include <libraries/mui.h>
#include <rexx/errors.h>
#include <rexx/storage.h>
#include <utility/hooks.h>
#include <utility/tagitem.h>
#include <workbench/startup.h>
#include <workbench/workbench.h>
#include <emul/emulregs.h>

#include <clib/alib_protos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/icon.h>
#include <proto/intuition.h>

static struct Library* sMUIMasterBase = nullptr;
#define MUIMASTER_BASE_NAME sMUIMasterBase
#include <ppcinline/muimaster.h>

namespace mozilla {
namespace widget {

namespace {

// Private custom class tags and methods for BlueFoxArea (Area.mui subclass).
constexpr ULONG kAreaTagBase = TAG_USER | 0x42460000UL;
constexpr ULONG MUIA_BlueFoxArea_Owner     = kAreaTagBase + 1;
constexpr ULONG MUIA_BlueFoxArea_MinWidth  = kAreaTagBase + 2;
constexpr ULONG MUIA_BlueFoxArea_MinHeight = kAreaTagBase + 3;
constexpr ULONG MUIA_BlueFoxArea_DefWidth  = kAreaTagBase + 4;
constexpr ULONG MUIA_BlueFoxArea_DefHeight = kAreaTagBase + 5;

constexpr ULONG MUIM_BlueFoxArea_Detach    = kAreaTagBase + 0x100;
constexpr ULONG MUIM_BlueFoxArea_SetLimits = kAreaTagBase + 0x101;
constexpr ULONG MUIM_BlueFoxArea_GetRect   = kAreaTagBase + 0x102;

struct MUIP_BlueFoxArea_SetLimits
{
  ULONG MethodID;
  int32_t minW;
  int32_t minH;
  int32_t defW;
  int32_t defH;
};

struct MUIP_BlueFoxArea_GetRect
{
  ULONG MethodID;
  int32_t* left;
  int32_t* top;
  int32_t* width;
  int32_t* height;
};

// Application menu and notification return IDs.
constexpr ULONG kMuiIdAboutMUI       = 0x42460002UL;
constexpr ULONG kMuiIdHide           = 0x42460003UL;
constexpr ULONG kMuiIdMuiSettings    = 0x42460004UL;
constexpr ULONG kMuiIdIconifiedTrue  = 0x42460005UL;
constexpr ULONG kMuiIdIconifiedFalse = 0x42460006UL;
constexpr ULONG kMuiIdModalCancel    = 0x42460100UL;
constexpr ULONG kMuiIdModalBtnBase   = 0x42460101UL;

struct BlueFoxAreaData
{
  nsWindow* owner;
  int32_t minWidth;
  int32_t minHeight;
  int32_t defWidth;
  int32_t defHeight;
  int32_t lastLeft;
  int32_t lastTop;
  int32_t lastWidth;
  int32_t lastHeight;
  bool shown;
  bool eventHandlerAdded;
  bool lmbDownInArea;
  bool rmbDownInArea;
  bool mmbDownInArea;
  struct MUI_EventHandlerNode ehn;
};

struct TrackedWindow
{
  Boopsiobject* win = nullptr;
  Boopsiobject* refWin = nullptr;
  Boopsiobject* menustrip = nullptr;
  nsTArray<char*>* menuStrings = nullptr;
};

struct DeferredDisposeWindow
{
  Boopsiobject* win = nullptr;
  nsTArray<char*>* menuStrings = nullptr;
};

struct DeferredWindowAction
{
  enum class Kind : uint8_t {
    CloseRequest,
    Activate,
    AmbientDrop,
    IDCMP,
    Resized,
    ChangeWindow,
    ShowNotify,
  };
  Kind kind = Kind::CloseRequest;
  nsWindow* window = nullptr;
  bool active = false;
  int32_t left = 0;
  int32_t top = 0;
  int32_t width = 0;
  int32_t height = 0;
  struct IntuiMessage imsg = {};
  nsTArray<nsCString> paths;
};

static struct MUI_CustomClass* sAreaClass = nullptr;
static Boopsiobject* sApp = nullptr;
static Boopsiobject* sLastActiveWindow = nullptr;
static struct DiskObject* sDiskObject = nullptr;
static MorphOSMUIEventCallbacks sCallbacks;
static void (*sMenuActionHandler)(uint32_t aReturnID) = nullptr;
static uint32_t sEventCounter = 0;
static uint32_t sMuiDispatchDepth = 0;
static ULONG sLastWaitSignals = 0;
static bool sSignalsStale = false;
static nsTArray<TrackedWindow>* sWindows = nullptr;
static nsTArray<DeferredDisposeWindow>* sDeferredDisposeWindows = nullptr;
static nsTArray<MorphOSMUIRexxCommand>* sPendingRexx = nullptr;
static nsTArray<DeferredWindowAction>* sPendingActions = nullptr;
static nsTArray<ULONG>* sDeferredReturnIds = nullptr;

static void
InvalidateSignals()
{
  sSignalsStale = true;
  sLastWaitSignals = 0;
  if (sCallbacks.onSignalsInvalidated) {
    sCallbacks.onSignalsInvalidated();
  }
}

static void
FreeMenuStrings(nsTArray<char*>* aPool)
{
  if (!aPool) {
    return;
  }
  for (size_t i = 0; i < aPool->Length(); ++i) {
    free((*aPool)[i]);
  }
  delete aPool;
}

static const char*
InternMenuString(nsTArray<char*>* aPool, const char* aStr)
{
  if (!aStr) {
    return "";
  }
  if (!aPool) {
    return aStr;
  }
  const size_t len = strlen(aStr);
  char* copy = static_cast<char*>(malloc(len + 1));
  if (!copy) {
    return aStr;
  }
  memcpy(copy, aStr, len + 1);
  aPool->AppendElement(copy);
  return copy;
}

static void
DrainDeferredDisposes()
{
  if (!sDeferredDisposeWindows || sDeferredDisposeWindows->IsEmpty() ||
      sMuiDispatchDepth > 0) {
    return;
  }
  nsTArray<DeferredDisposeWindow> toDispose;
  toDispose.SwapElements(*sDeferredDisposeWindows);
  for (size_t i = 0; i < toDispose.Length(); ++i) {
    Boopsiobject* win = toDispose[i].win;
    if (win) {
      if (sApp) {
        SetAttrs(win, MUIA_Window_Open, FALSE, TAG_DONE);
        DoMethod(sApp, OM_REMMEMBER, win);
      }
      if (sMUIMasterBase) {
        MUI_DisposeObject(win);
      }
    }
    FreeMenuStrings(toDispose[i].menuStrings);
  }
  InvalidateSignals();
}

struct MuiDispatchGuard
{
  MuiDispatchGuard() { ++sMuiDispatchDepth; }
  ~MuiDispatchGuard()
  {
    --sMuiDispatchDepth;
    if (sMuiDispatchDepth == 0) {
      DrainDeferredDisposes();
    }
  }
};

// Walk a TagItem list without pulling in utility.library.
static ULONG
GetTagValue(const struct TagItem* aTags, Tag aTag, ULONG aDefault)
{
  const struct TagItem* cur = aTags;
  while (cur) {
    switch (cur->ti_Tag) {
      case TAG_DONE:
        return aDefault;
      case TAG_IGNORE:
        ++cur;
        break;
      case TAG_MORE:
        cur = reinterpret_cast<const struct TagItem*>(cur->ti_Data);
        break;
      case TAG_SKIP:
        cur += 1 + cur->ti_Data;
        break;
      default:
        if (cur->ti_Tag == aTag) {
          return cur->ti_Data;
        }
        ++cur;
        break;
    }
  }
  return aDefault;
}

static inline Boopsiobject*
MuiNewObj(const char* aClass, struct TagItem* aTags)
{
  return MUI_NewObjectA(const_cast<char*>(aClass), aTags);
}

static inline bool
IsInArea(Boopsiobject* aObj, LONG aX, LONG aY)
{
  return aX >= _mleft(aObj) && aX <= _mright(aObj) &&
         aY >= _mtop(aObj) && aY <= _mbottom(aObj);
}

static bool
NextARexxToken(const char*& aPtr, nsACString& aOut)
{
  aOut.Truncate();
  while (*aPtr == ' ' || *aPtr == '\t' || *aPtr == '\r' || *aPtr == '\n') {
    ++aPtr;
  }
  if (!*aPtr) {
    return false;
  }

  if (*aPtr == '"' || *aPtr == '\'') {
    char quote = *aPtr++;
    while (*aPtr && *aPtr != quote) {
      aOut.Append(*aPtr++);
    }
    if (*aPtr == quote) {
      ++aPtr;
    }
    return true;
  }

  while (*aPtr && *aPtr != ' ' && *aPtr != '\t' &&
         *aPtr != '\r' && *aPtr != '\n') {
    if ((*aPtr == '"' || *aPtr == '\'') && !aOut.IsEmpty() &&
        aOut.Last() == '=') {
      char quote = *aPtr++;
      while (*aPtr && *aPtr != quote) {
        aOut.Append(*aPtr++);
      }
      if (*aPtr == quote) {
        ++aPtr;
      }
      break;
    }
    aOut.Append(*aPtr++);
  }
  return true;
}

// PPC EmulLibEntry hook for MUIA_Application_Commands "SHOW".
// Overrides MUI's built-in SHOW so SHOW both uniconifies if iconified and
// raises/activates BlueFox when already uniconified behind another window.
static ULONG
ShowCmdHookImpl(struct Hook* aHook, Boopsiobject* aApp, ULONG* aParams)
{
  MuiDispatchGuard guard;
  (void)aHook;
  (void)aApp;
  (void)aParams;
  if (sPendingRexx) {
    MorphOSMUIRexxCommand cmd;
    cmd.kind = MorphOSMUIRexxCommand::Kind::Show;
    sPendingRexx->AppendElement(cmd);
    ++sEventCounter;
  }
  return RC_OK;
}

static ULONG
ShowCmdHookGate(void)
{
  return ShowCmdHookImpl(reinterpret_cast<struct Hook*>(REG_A0),
                         reinterpret_cast<Boopsiobject*>(REG_A2),
                         reinterpret_cast<ULONG*>(REG_A1));
}

static const struct EmulLibEntry sShowCmdHookEntry = {
  TRAP_LIB, 0, reinterpret_cast<void (*)(void)>(ShowCmdHookGate)
};

static struct Hook sShowCmdHook = {
  { nullptr, nullptr },
  reinterpret_cast<ULONG (*)()>(const_cast<struct EmulLibEntry*>(&sShowCmdHookEntry)),
  nullptr,
  nullptr
};

static struct MUI_Command sRexxCommands[] = {
  { const_cast<char*>("SHOW"), nullptr, 0, &sShowCmdHook, { 0, 0, 0, 0, 0 } },
  { nullptr, nullptr, 0, nullptr, { 0, 0, 0, 0, 0 } }
};

// PPC EmulLibEntry hook for MUIA_Application_RexxHook.
// Queues parsed commands instead of re-entering Gecko synchronously so MUI
// replies to the RexxMsg immediately.
static ULONG
RexxHookImpl(struct Hook* aHook, Boopsiobject* aApp, struct RexxMsg* aMsg)
{
  MuiDispatchGuard guard;
  (void)aHook;
  (void)aApp;
  if (!aMsg || (aMsg->rm_Action & RXCODEMASK) != RXCOMM || !ARG0(aMsg)) {
    return RC_ERROR;
  }

  nsAutoCString cmdLine(reinterpret_cast<const char*>(ARG0(aMsg)));
  const char* ptr = cmdLine.get();
  nsAutoCString verb;
  if (!NextARexxToken(ptr, verb)) {
    return RC_ERROR;
  }

  if (verb.LowerCaseEqualsLiteral("screentofront") ||
      verb.LowerCaseEqualsLiteral("show")) {
    if (sPendingRexx) {
      MorphOSMUIRexxCommand cmd;
      cmd.kind = MorphOSMUIRexxCommand::Kind::Show;
      sPendingRexx->AppendElement(cmd);
      ++sEventCounter;
    }
    return RC_OK;
  }

  if (verb.LowerCaseEqualsLiteral("open") ||
      verb.LowerCaseEqualsLiteral("openurl") ||
      verb.LowerCaseEqualsLiteral("gotourl")) {
    nsAutoCString url;
    bool newWindow = false;
    nsAutoCString tok;
    while (NextARexxToken(ptr, tok)) {
      if (tok.LowerCaseEqualsLiteral("newwindow") ||
          tok.LowerCaseEqualsLiteral("newwin")) {
        newWindow = true;
      } else if (tok.LowerCaseEqualsLiteral("newtab")) {
        newWindow = false;
      } else if (tok.LowerCaseEqualsLiteral("url")) {
        continue;
      } else if (tok.Length() >= 4 && !strncasecmp(tok.get(), "url=", 4)) {
        url.Assign(tok.get() + 4, tok.Length() - 4);
      } else if (url.IsEmpty()) {
        url.Assign(tok);
      }
    }

    if (sPendingRexx) {
      MorphOSMUIRexxCommand cmd;
      if (url.IsEmpty()) {
        cmd.kind = MorphOSMUIRexxCommand::Kind::Show;
      } else {
        cmd.kind = MorphOSMUIRexxCommand::Kind::OpenURL;
        cmd.url = url;
        cmd.newWindow = newWindow;
      }
      sPendingRexx->AppendElement(cmd);
      ++sEventCounter;
    }
    return RC_OK;
  }

  return RC_ERROR;
}

static ULONG
RexxHookGate(void)
{
  return RexxHookImpl(reinterpret_cast<struct Hook*>(REG_A0),
                      reinterpret_cast<Boopsiobject*>(REG_A2),
                      reinterpret_cast<struct RexxMsg*>(REG_A1));
}

static const struct EmulLibEntry sRexxHookEntry = {
  TRAP_LIB, 0, reinterpret_cast<void (*)(void)>(RexxHookGate)
};

static struct Hook sRexxHook = {
  { nullptr, nullptr },
  reinterpret_cast<ULONG (*)()>(const_cast<struct EmulLibEntry*>(&sRexxHookEntry)),
  nullptr,
  nullptr
};

static nsWindow*
WindowOwnerFromMuiWindow(Boopsiobject* aMuiWin)
{
  if (!aMuiWin) {
    return nullptr;
  }
  ULONG ud = 0;
  GetAttr(MUIA_UserData, aMuiWin, &ud);
  return reinterpret_cast<nsWindow*>(ud);
}

// Notification hook for MUIA_Window_CloseRequest.
// Deferred so Gecko's Destroy() never disposes the Window object while its
// own OM_SET notification is on the call stack.
static ULONG
WindowCloseHookImpl(struct Hook* aHook, Boopsiobject* aWin, APTR aParam)
{
  MuiDispatchGuard guard;
  (void)aHook;
  (void)aParam;
  nsWindow* owner = WindowOwnerFromMuiWindow(aWin);
  if (owner && sPendingActions) {
    DeferredWindowAction action;
    action.kind = DeferredWindowAction::Kind::CloseRequest;
    action.window = owner;
    sPendingActions->AppendElement(action);
    ++sEventCounter;
  }
  return 0;
}

static ULONG
WindowCloseHookGate(void)
{
  return WindowCloseHookImpl(reinterpret_cast<struct Hook*>(REG_A0),
                             reinterpret_cast<Boopsiobject*>(REG_A2),
                             reinterpret_cast<APTR>(REG_A1));
}

static const struct EmulLibEntry sWindowCloseHookEntry = {
  TRAP_LIB, 0, reinterpret_cast<void (*)(void)>(WindowCloseHookGate)
};

static struct Hook sWindowCloseHook = {
  { nullptr, nullptr },
  reinterpret_cast<ULONG (*)()>(const_cast<struct EmulLibEntry*>(&sWindowCloseHookEntry)),
  nullptr,
  nullptr
};

// Notification hook for MUIA_Window_Activate.
static ULONG
WindowActivateHookImpl(struct Hook* aHook, Boopsiobject* aWin, ULONG* aParams)
{
  MuiDispatchGuard guard;
  (void)aHook;
  const bool active = aParams && aParams[0] != 0;
  if (active) {
    sLastActiveWindow = aWin;
  } else if (sLastActiveWindow == aWin) {
    sLastActiveWindow = nullptr;
  }

  nsWindow* owner = WindowOwnerFromMuiWindow(aWin);
  if (owner && sPendingActions) {
    DeferredWindowAction action;
    action.kind = DeferredWindowAction::Kind::Activate;
    action.window = owner;
    action.active = active;
    sPendingActions->AppendElement(action);
    ++sEventCounter;
  }
  return 0;
}

static ULONG
WindowActivateHookGate(void)
{
  return WindowActivateHookImpl(reinterpret_cast<struct Hook*>(REG_A0),
                                reinterpret_cast<Boopsiobject*>(REG_A2),
                                reinterpret_cast<ULONG*>(REG_A1));
}

static const struct EmulLibEntry sWindowActivateHookEntry = {
  TRAP_LIB, 0, reinterpret_cast<void (*)(void)>(WindowActivateHookGate)
};

static struct Hook sWindowActivateHook = {
  { nullptr, nullptr },
  reinterpret_cast<ULONG (*)()>(const_cast<struct EmulLibEntry*>(&sWindowActivateHookEntry)),
  nullptr,
  nullptr
};

// Notification hook for MUIA_AppMessage (Ambient drag-and-drop onto Window or
// AppIcon). Copies all WBArg paths synchronously before MUI replies the
// AppMessage, then queues delivery onto the event loop.
static ULONG
AppMessageHookImpl(struct Hook* aHook, Boopsiobject* aWin,
                   struct AppMessage** aParams)
{
  MuiDispatchGuard guard;
  (void)aHook;
  struct AppMessage* appMsg = aParams ? *aParams : nullptr;
  nsWindow* owner = WindowOwnerFromMuiWindow(aWin);
  if (!appMsg || !owner) {
    return 0;
  }

  DeferredWindowAction action;
  action.kind = DeferredWindowAction::Kind::AmbientDrop;
  action.window = owner;
  action.left = appMsg->am_MouseX;
  action.top = appMsg->am_MouseY;

  if (appMsg->am_NumArgs > 0 && appMsg->am_ArgList) {
    for (LONG i = 0; i < appMsg->am_NumArgs; ++i) {
      const struct WBArg& arg = appMsg->am_ArgList[i];
      char buf[1024];
      buf[0] = '\0';
      if (arg.wa_Lock) {
        if (!NameFromLock(arg.wa_Lock, reinterpret_cast<STRPTR>(buf),
                          sizeof(buf))) {
          continue;
        }
        if (arg.wa_Name && arg.wa_Name[0] != '\0') {
          if (!AddPart(reinterpret_cast<STRPTR>(buf),
                       reinterpret_cast<CONST_STRPTR>(arg.wa_Name),
                       sizeof(buf))) {
            continue;
          }
        }
        if (buf[0] != '\0') {
          action.paths.AppendElement(nsCString(buf));
        }
      } else if (arg.wa_Name && arg.wa_Name[0] != '\0') {
        action.paths.AppendElement(
          nsCString(reinterpret_cast<const char*>(arg.wa_Name)));
      }
    }
  }

  if (!action.paths.IsEmpty() && sPendingActions) {
    sPendingActions->AppendElement(action);
    ++sEventCounter;
  }
  return 0;
}

static ULONG
AppMessageHookGate(void)
{
  return AppMessageHookImpl(reinterpret_cast<struct Hook*>(REG_A0),
                            reinterpret_cast<Boopsiobject*>(REG_A2),
                            reinterpret_cast<struct AppMessage**>(REG_A1));
}

static const struct EmulLibEntry sAppMessageHookEntry = {
  TRAP_LIB, 0, reinterpret_cast<void (*)(void)>(AppMessageHookGate)
};

static struct Hook sAppMessageHook = {
  { nullptr, nullptr },
  reinterpret_cast<ULONG (*)()>(const_cast<struct EmulLibEntry*>(&sAppMessageHookEntry)),
  nullptr,
  nullptr
};

static void
QueueIDCMPEvent(nsWindow* aOwner, const struct IntuiMessage* aImsg)
{
  if (!aOwner || !aImsg || !sPendingActions) {
    return;
  }
  if (aImsg->Class == IDCMP_INTUITICKS) {
    for (size_t i = sPendingActions->Length(); i > 0; --i) {
      DeferredWindowAction& existing = (*sPendingActions)[i - 1];
      if (existing.kind == DeferredWindowAction::Kind::IDCMP &&
          existing.window == aOwner &&
          existing.imsg.Class == IDCMP_INTUITICKS) {
        existing.imsg = *aImsg;
        return;
      }
    }
  }
  if (aImsg->Class == IDCMP_MOUSEMOVE && !sPendingActions->IsEmpty()) {
    const UWORD kMouseButtonMask =
      IEQUALIFIER_LEFTBUTTON | IEQUALIFIER_RBUTTON | IEQUALIFIER_MIDBUTTON;
    DeferredWindowAction& last = sPendingActions->LastElement();
    if (last.kind == DeferredWindowAction::Kind::IDCMP &&
        last.window == aOwner &&
        last.imsg.Class == IDCMP_MOUSEMOVE &&
        ((last.imsg.Qualifier ^ aImsg->Qualifier) & kMouseButtonMask) == 0) {
      last.imsg = *aImsg;
      return;
    }
  }
  DeferredWindowAction action;
  action.kind = DeferredWindowAction::Kind::IDCMP;
  action.window = aOwner;
  action.imsg = *aImsg;
  sPendingActions->AppendElement(action);
}

static void
QueueGeometryAction(DeferredWindowAction::Kind aKind, nsWindow* aOwner,
                    int32_t aLeft, int32_t aTop,
                    int32_t aWidth, int32_t aHeight)
{
  if (!aOwner || !sPendingActions) {
    return;
  }
  for (size_t i = sPendingActions->Length(); i > 0; --i) {
    DeferredWindowAction& existing = (*sPendingActions)[i - 1];
    if (existing.kind == aKind && existing.window == aOwner) {
      existing.left = aLeft;
      existing.top = aTop;
      existing.width = aWidth;
      existing.height = aHeight;
      return;
    }
  }
  DeferredWindowAction action;
  action.kind = aKind;
  action.window = aOwner;
  action.left = aLeft;
  action.top = aTop;
  action.width = aWidth;
  action.height = aHeight;
  sPendingActions->AppendElement(action);
}

static void
QueueShowNotify(nsWindow* aOwner)
{
  if (!aOwner || !sPendingActions) {
    return;
  }
  bool hasShowNotify = false;
  for (size_t i = sPendingActions->Length(); i > 0; --i) {
    DeferredWindowAction& existing = (*sPendingActions)[i - 1];
    if (existing.window != aOwner) {
      continue;
    }
    // AreaShow already updated geometry on the owner; drop superseded
    // Resized/ChangeWindow entries and coalesce duplicate ShowNotify actions.
    if (existing.kind == DeferredWindowAction::Kind::Resized ||
        existing.kind == DeferredWindowAction::Kind::ChangeWindow) {
      sPendingActions->RemoveElementAt(i - 1);
    } else if (existing.kind == DeferredWindowAction::Kind::ShowNotify) {
      hasShowNotify = true;
    }
  }
  if (hasShowNotify) {
    return;
  }
  DeferredWindowAction action;
  action.kind = DeferredWindowAction::Kind::ShowNotify;
  action.window = aOwner;
  sPendingActions->AppendElement(action);
}

// BlueFoxArea (Area.mui subclass) methods.
static ULONG
AreaNew(struct IClass* aCl, Boopsiobject* aObj, struct opSet* aMsg)
{
  aObj = reinterpret_cast<Boopsiobject*>(
    DoSuperMethodA(aCl, aObj, reinterpret_cast<Msg>(aMsg)));
  if (!aObj) {
    return 0;
  }

  auto* data = static_cast<BlueFoxAreaData*>(INST_DATA(aCl, aObj));
  memset(data, 0, sizeof(*data));

  const struct TagItem* tags = aMsg ? aMsg->ops_AttrList : nullptr;
  data->owner = reinterpret_cast<nsWindow*>(
    GetTagValue(tags, MUIA_BlueFoxArea_Owner, 0));
  data->minWidth = std::max<int32_t>(
    1, static_cast<int32_t>(GetTagValue(tags, MUIA_BlueFoxArea_MinWidth, 160)));
  data->minHeight = std::max<int32_t>(
    1, static_cast<int32_t>(GetTagValue(tags, MUIA_BlueFoxArea_MinHeight, 120)));
  data->defWidth = std::max<int32_t>(
    data->minWidth,
    static_cast<int32_t>(GetTagValue(tags, MUIA_BlueFoxArea_DefWidth, 900)));
  data->defHeight = std::max<int32_t>(
    data->minHeight,
    static_cast<int32_t>(GetTagValue(tags, MUIA_BlueFoxArea_DefHeight, 700)));

  return reinterpret_cast<ULONG>(aObj);
}

static ULONG
AreaAskMinMax(struct IClass* aCl, Boopsiobject* aObj,
              struct MUIP_AskMinMax* aMsg)
{
  DoSuperMethodA(aCl, aObj, reinterpret_cast<Msg>(aMsg));
  auto* data = static_cast<BlueFoxAreaData*>(INST_DATA(aCl, aObj));

  int32_t defW = std::max<int32_t>(data->defWidth, 1);
  int32_t defH = std::max<int32_t>(data->defHeight, 1);
  int32_t minW = std::max<int32_t>(1, std::min<int32_t>(data->minWidth, defW));
  int32_t minH = std::max<int32_t>(1, std::min<int32_t>(data->minHeight, defH));

  if (struct Screen* scr = _screen(aObj)) {
    const int32_t maxDefW = std::max<int32_t>(64, scr->Width - 24);
    const int32_t maxDefH = std::max<int32_t>(64, scr->Height - 64);
    if (defW > maxDefW) {
      defW = maxDefW;
    }
    if (defH > maxDefH) {
      defH = maxDefH;
    }
    if (minW > defW) {
      minW = defW;
    }
    if (minH > defH) {
      minH = defH;
    }
  }

  aMsg->MinMaxInfo->MinWidth  += minW;
  aMsg->MinMaxInfo->MinHeight += minH;
  aMsg->MinMaxInfo->DefWidth  += defW;
  aMsg->MinMaxInfo->DefHeight += defH;
  aMsg->MinMaxInfo->MaxWidth  += MUI_MAXMAX;
  aMsg->MinMaxInfo->MaxHeight += MUI_MAXMAX;
  return 0;
}

static ULONG
AreaSetup(struct IClass* aCl, Boopsiobject* aObj, Msg aMsg)
{
  if (!DoSuperMethodA(aCl, aObj, aMsg)) {
    return FALSE;
  }

  auto* data = static_cast<BlueFoxAreaData*>(INST_DATA(aCl, aObj));
  memset(&data->ehn, 0, sizeof(data->ehn));
  data->ehn.ehn_Priority = 1;
  data->ehn.ehn_Flags    = MUI_EHF_GUIMODE;
  data->ehn.ehn_Object   = aObj;
  data->ehn.ehn_Class    = aCl;
  data->ehn.ehn_Events   = IDCMP_MOUSEBUTTONS | IDCMP_MOUSEMOVE |
                           IDCMP_RAWKEY | IDCMP_CHANGEWINDOW;
  DoMethod(_win(aObj), MUIM_Window_AddEventHandler, &data->ehn);
  data->eventHandlerAdded = true;
  return TRUE;
}

static ULONG
AreaCleanup(struct IClass* aCl, Boopsiobject* aObj, Msg aMsg)
{
  auto* data = static_cast<BlueFoxAreaData*>(INST_DATA(aCl, aObj));
  data->lmbDownInArea = false;
  data->rmbDownInArea = false;
  data->mmbDownInArea = false;
  if (data->eventHandlerAdded) {
    DoMethod(_win(aObj), MUIM_Window_RemEventHandler, &data->ehn);
    data->eventHandlerAdded = false;
  }
  if (data->owner) {
    data->owner->OnMUICleanup();
  }
  return DoSuperMethodA(aCl, aObj, aMsg);
}

static ULONG
AreaShow(struct IClass* aCl, Boopsiobject* aObj, Msg aMsg)
{
  if (!DoSuperMethodA(aCl, aObj, aMsg)) {
    return FALSE;
  }

  auto* data = static_cast<BlueFoxAreaData*>(INST_DATA(aCl, aObj));
  data->shown = true;
  data->lastLeft = _mleft(aObj);
  data->lastTop = _mtop(aObj);
  data->lastWidth = _mwidth(aObj);
  data->lastHeight = _mheight(aObj);
  ++sEventCounter;

  if (data->owner) {
    // Bind native pointers and ensure an initial surface exists; defer Gecko
    // resize/invalidate notifications (and live-resize reallocations) until
    // after MUI unwinds.
    data->owner->OnMUIShow(_window(aObj), _screen(aObj),
                           data->lastLeft, data->lastTop,
                           data->lastWidth, data->lastHeight);
    QueueShowNotify(data->owner);
  }
  return TRUE;
}

static ULONG
AreaHide(struct IClass* aCl, Boopsiobject* aObj, Msg aMsg)
{
  auto* data = static_cast<BlueFoxAreaData*>(INST_DATA(aCl, aObj));
  data->shown = false;
  data->lmbDownInArea = false;
  data->rmbDownInArea = false;
  data->mmbDownInArea = false;
  ++sEventCounter;

  if (data->owner) {
    data->owner->OnMUIHide();
  }
  return DoSuperMethodA(aCl, aObj, aMsg);
}

static ULONG
AreaDraw(struct IClass* aCl, Boopsiobject* aObj, struct MUIP_Draw* aMsg)
{
  DoSuperMethodA(aCl, aObj, reinterpret_cast<Msg>(aMsg));

  if (!(aMsg->flags & (MADF_DRAWOBJECT | MADF_DRAWUPDATE))) {
    return 0;
  }

  auto* data = static_cast<BlueFoxAreaData*>(INST_DATA(aCl, aObj));
  const int32_t left = _mleft(aObj);
  const int32_t top = _mtop(aObj);
  const int32_t width = _mwidth(aObj);
  const int32_t height = _mheight(aObj);

  if (left != data->lastLeft || top != data->lastTop ||
      width != data->lastWidth || height != data->lastHeight) {
    data->lastLeft = left;
    data->lastTop = top;
    data->lastWidth = width;
    data->lastHeight = height;
    ++sEventCounter;
    // Defer resize reallocation and Gecko reflow outside MUIM_Draw so we never
    // run VRAM allocation or JS onresize while Intuition holds a refresh lock.
    if (data->owner) {
      QueueGeometryAction(DeferredWindowAction::Kind::Resized,
                          data->owner, left, top, width, height);
    }
  }

  if (data->owner) {
    data->owner->OnMUIDraw(_rp(aObj), left, top, width, height,
                           (aMsg->flags & MADF_DRAWOBJECT) != 0);
  }
  return 0;
}

static ULONG
AreaHandleEvent(struct IClass* aCl, Boopsiobject* aObj,
                struct MUIP_HandleEvent* aMsg)
{
  if (!aMsg || !aMsg->imsg) {
    return 0;
  }

  auto* data = static_cast<BlueFoxAreaData*>(INST_DATA(aCl, aObj));
  if (!data->owner) {
    return 0;
  }

  struct IntuiMessage* imsg = aMsg->imsg;

  // Queue every Intuition message by value instead of calling Gecko inside
  // MUIM_HandleEvent so JS/dialog actions cannot destroy the Window.mui
  // currently on MUI's call stack.
  switch (imsg->Class) {
    case IDCMP_MOUSEBUTTONS: {
      const bool inside = IsInArea(aObj, imsg->MouseX, imsg->MouseY);
      const UWORD code = imsg->Code;
      const bool isRelease = (code & IECODE_UP_PREFIX) != 0;
      const UWORD baseCode = code & ~IECODE_UP_PREFIX;

      bool* tracked = nullptr;
      if (baseCode == IECODE_LBUTTON) {
        tracked = &data->lmbDownInArea;
      } else if (baseCode == IECODE_RBUTTON) {
        tracked = &data->rmbDownInArea;
      } else if (baseCode == IECODE_MBUTTON) {
        tracked = &data->mmbDownInArea;
      }

      if (!isRelease) {
        if (!inside) {
          return 0;
        }
        if (tracked) {
          *tracked = true;
        }
        ++sEventCounter;
        QueueIDCMPEvent(data->owner, imsg);
        return MUI_EventHandlerRC_Eat;
      }

      // Only deliver a button release to Gecko if the corresponding press
      // started inside BlueFoxArea (so releasing RMB after interacting with
      // the MorphOS top screenbar menu never spawns a stray web context menu,
      // while drags that exit the window still receive SELECTUP).
      if (tracked) {
        const bool wasDownInArea = *tracked;
        *tracked = false;
        if (!wasDownInArea) {
          return 0;
        }
        ++sEventCounter;
        QueueIDCMPEvent(data->owner, imsg);
        return inside ? MUI_EventHandlerRC_Eat : 0;
      }

      if (inside) {
        ++sEventCounter;
        QueueIDCMPEvent(data->owner, imsg);
        return MUI_EventHandlerRC_Eat;
      }
      return 0;
    }

    case IDCMP_MOUSEMOVE:
      ++sEventCounter;
      QueueIDCMPEvent(data->owner, imsg);
      return 0;

    case IDCMP_RAWKEY:
      ++sEventCounter;
      QueueIDCMPEvent(data->owner, imsg);
      return MUI_EventHandlerRC_Eat;

    case IDCMP_INTUITICKS:
      QueueIDCMPEvent(data->owner, imsg);
      return 0;

    case IDCMP_CHANGEWINDOW: {
      ++sEventCounter;
      const int32_t left = _mleft(aObj);
      const int32_t top = _mtop(aObj);
      const int32_t width = _mwidth(aObj);
      const int32_t height = _mheight(aObj);
      data->lastLeft = left;
      data->lastTop = top;
      data->lastWidth = width;
      data->lastHeight = height;
      QueueGeometryAction(DeferredWindowAction::Kind::ChangeWindow,
                          data->owner, left, top, width, height);
      return 0;
    }

    default:
      return 0;
  }
}

static ULONG
AreaDetach(struct IClass* aCl, Boopsiobject* aObj)
{
  auto* data = static_cast<BlueFoxAreaData*>(INST_DATA(aCl, aObj));
  data->owner = nullptr;
  return 0;
}

static ULONG
AreaSetLimits(struct IClass* aCl, Boopsiobject* aObj,
              struct MUIP_BlueFoxArea_SetLimits* aMsg)
{
  auto* data = static_cast<BlueFoxAreaData*>(INST_DATA(aCl, aObj));
  data->minWidth = std::max<int32_t>(1, aMsg->minW);
  data->minHeight = std::max<int32_t>(1, aMsg->minH);
  data->defWidth = std::max<int32_t>(data->minWidth, aMsg->defW);
  data->defHeight = std::max<int32_t>(data->minHeight, aMsg->defH);
  return 0;
}

static ULONG
AreaGetRect(struct IClass* aCl, Boopsiobject* aObj,
            struct MUIP_BlueFoxArea_GetRect* aMsg)
{
  auto* data = static_cast<BlueFoxAreaData*>(INST_DATA(aCl, aObj));
  if (!data->shown) {
    return FALSE;
  }
  if (aMsg->left) {
    *aMsg->left = _mleft(aObj);
  }
  if (aMsg->top) {
    *aMsg->top = _mtop(aObj);
  }
  if (aMsg->width) {
    *aMsg->width = _mwidth(aObj);
  }
  if (aMsg->height) {
    *aMsg->height = _mheight(aObj);
  }
  return TRUE;
}

static ULONG BlueFoxAreaDispatcher(void);
static struct EmulLibEntry sBlueFoxAreaGate = {
  TRAP_LIB, 0, reinterpret_cast<void (*)(void)>(BlueFoxAreaDispatcher)
};

static ULONG
BlueFoxAreaDispatcher(void)
{
  MuiDispatchGuard guard;
  struct IClass* cl = reinterpret_cast<struct IClass*>(REG_A0);
  Msg msg = reinterpret_cast<Msg>(REG_A1);
  Boopsiobject* obj = reinterpret_cast<Boopsiobject*>(REG_A2);

  switch (msg->MethodID) {
    case OM_NEW:
      return AreaNew(cl, obj, reinterpret_cast<struct opSet*>(msg));
    case MUIM_AskMinMax:
      return AreaAskMinMax(cl, obj, reinterpret_cast<struct MUIP_AskMinMax*>(msg));
    case MUIM_Setup:
      return AreaSetup(cl, obj, msg);
    case MUIM_Cleanup:
      return AreaCleanup(cl, obj, msg);
    case MUIM_Show:
      return AreaShow(cl, obj, msg);
    case MUIM_Hide:
      return AreaHide(cl, obj, msg);
    case MUIM_Draw:
      return AreaDraw(cl, obj, reinterpret_cast<struct MUIP_Draw*>(msg));
    case MUIM_HandleEvent:
      return AreaHandleEvent(cl, obj,
                             reinterpret_cast<struct MUIP_HandleEvent*>(msg));
    case MUIM_ContextMenuBuild:
      // Combined with MUIA_ContextMenu, TRUE: right-clicks inside the web view
      // stay with Gecko while titlebar right-clicks open the top screenbar menu.
      return 0;
    case MUIM_BlueFoxArea_Detach:
      return AreaDetach(cl, obj);
    case MUIM_BlueFoxArea_SetLimits:
      return AreaSetLimits(cl, obj,
                           reinterpret_cast<struct MUIP_BlueFoxArea_SetLimits*>(msg));
    case MUIM_BlueFoxArea_GetRect:
      return AreaGetRect(cl, obj,
                         reinterpret_cast<struct MUIP_BlueFoxArea_GetRect*>(msg));
    default:
      return DoSuperMethodA(cl, obj, msg);
  }
}

static void
HandleReturnID(ULONG aId)
{
  switch (aId) {
    case MUIV_Application_ReturnID_Quit:
      if (sCallbacks.onQuit) {
        sCallbacks.onQuit();
      }
      break;

    case kMuiIdAboutMUI:
      if (sApp) {
        DoMethod(sApp, MUIM_Application_AboutMUI,
                 reinterpret_cast<ULONG>(MorphOSMUI::GetActiveOrPrimaryWindow()));
        InvalidateSignals();
      }
      break;

    case kMuiIdHide:
      if (sApp) {
        SetAttrs(sApp, MUIA_Application_Iconified, TRUE, TAG_DONE);
        InvalidateSignals();
      }
      break;

    case kMuiIdMuiSettings:
      if (sApp) {
        DoMethod(sApp, MUIM_Application_OpenConfigWindow, 0, nullptr);
        InvalidateSignals();
      }
      break;

    case kMuiIdIconifiedTrue:
      if (sCallbacks.onIconifiedChanged) {
        sCallbacks.onIconifiedChanged(true);
      }
      break;

    case kMuiIdIconifiedFalse:
      if (sCallbacks.onIconifiedChanged) {
        sCallbacks.onIconifiedChanged(false);
      }
      break;

    default:
      if (aId >= MorphOSMUI::kDynamicMenuIdBase &&
          aId <= MorphOSMUI::kDynamicMenuIdMax &&
          sMenuActionHandler) {
        sMenuActionHandler(aId);
      }
      break;
  }
}

constexpr int kMaxSubmenuDepth = 6;

static Boopsiobject*
CreateMuiMenuItemObj(const MorphOSMUIMenuItem& aItem,
                     int aDepth,
                     nsTArray<char*>* aStringPool)
{
  if (!sApp) {
    return nullptr;
  }

  if (aItem.kind == MorphOSMUIMenuItem::Kind::Separator) {
    // NM_BARLABEL is a sentinel (-1), not a C string; never set CopyStrings.
    struct TagItem sepTags[] = {
      { MUIA_Menuitem_Title, reinterpret_cast<ULONG>(NM_BARLABEL) },
      { TAG_DONE, 0 }
    };
    return MuiNewObj(MUIC_Menuitem, sepTags);
  }

  const bool isSubmenu =
    (aItem.kind == MorphOSMUIMenuItem::Kind::Submenu && aDepth < kMaxSubmenuDepth);
  const char* title =
    InternMenuString(aStringPool, aItem.label.IsEmpty() ? " " : aItem.label.get());
  const bool hasShortcut = !isSubmenu && !aItem.shortcut.IsEmpty();
  const char* shortcut =
    hasShortcut ? InternMenuString(aStringPool, aItem.shortcut.get()) : "";

  // CopyStrings must precede Title/Shortcut in the tag list; we also retain
  // strings in aStringPool across rebuilds because MUI_Menuitem.doc only
  // guarantees CopyStrings covers Title and not Shortcut.
  struct TagItem itemTags[] = {
    { MUIA_Menuitem_CopyStrings, TRUE },
    { MUIA_Menuitem_Title, reinterpret_cast<ULONG>(title) },
    { hasShortcut ? MUIA_Menuitem_Shortcut : TAG_IGNORE,
      reinterpret_cast<ULONG>(shortcut) },
    { hasShortcut ? MUIA_Menuitem_CommandString : TAG_IGNORE,
      static_cast<ULONG>(aItem.commandString ? TRUE : FALSE) },
    { MUIA_Menuitem_Enabled, static_cast<ULONG>(aItem.enabled ? TRUE : FALSE) },
    { MUIA_Menuitem_Checkit, static_cast<ULONG>((!isSubmenu && aItem.checkit) ? TRUE : FALSE) },
    { MUIA_Menuitem_Toggle, static_cast<ULONG>((!isSubmenu && aItem.checkit && aItem.toggle) ? TRUE : FALSE) },
    { (!isSubmenu && aItem.checkit) ? MUIA_Menuitem_Checked : TAG_IGNORE,
      static_cast<ULONG>(aItem.checked ? TRUE : FALSE) },
    { TAG_DONE, 0 }
  };

  Boopsiobject* obj = MuiNewObj(MUIC_Menuitem, itemTags);
  if (!obj) {
    return nullptr;
  }

  if (isSubmenu) {
    for (size_t i = 0; i < aItem.children.Length(); ++i) {
      if (Boopsiobject* child = CreateMuiMenuItemObj(aItem.children[i],
                                                     aDepth + 1, aStringPool)) {
        DoMethod(obj, MUIM_Family_AddTail, child);
      }
    }
  } else if (aItem.returnID != 0) {
    DoMethod(obj, MUIM_Notify, MUIA_Menuitem_Trigger, MUIV_EveryTime,
             sApp, 2, MUIM_Application_ReturnID, static_cast<ULONG>(aItem.returnID));
  }

  return obj;
}

static Boopsiobject*
CreateMuiTopMenuObj(const MorphOSMUITopMenu& aMenu,
                    nsTArray<char*>* aStringPool)
{
  const char* title =
    InternMenuString(aStringPool, aMenu.title.IsEmpty() ? " " : aMenu.title.get());
  struct TagItem menuTags[] = {
    { MUIA_Menu_CopyStrings, TRUE },
    { MUIA_Menu_Title, reinterpret_cast<ULONG>(title) },
    { MUIA_Menu_Enabled, static_cast<ULONG>(aMenu.enabled ? TRUE : FALSE) },
    { TAG_DONE, 0 }
  };

  Boopsiobject* menuObj = MuiNewObj(MUIC_Menu, menuTags);
  if (!menuObj) {
    return nullptr;
  }

  for (size_t i = 0; i < aMenu.items.Length(); ++i) {
    if (Boopsiobject* item = CreateMuiMenuItemObj(aMenu.items[i], 1, aStringPool)) {
      DoMethod(menuObj, MUIM_Family_AddTail, item);
    }
  }

  return menuObj;
}

static Boopsiobject*
BuildBlueFoxAppMenu(uint32_t aAboutReturnID, nsTArray<char*>* aStringPool)
{
  MorphOSMUITopMenu menu;
  menu.title.AssignLiteral("BlueFox");

  auto addAction = [&](const char* aLabel, const char* aShortcut, ULONG aId) {
    MorphOSMUIMenuItem item;
    item.kind = MorphOSMUIMenuItem::Kind::Item;
    item.label.Assign(aLabel);
    if (aShortcut) {
      item.shortcut.Assign(aShortcut);
      item.commandString = false;
    }
    item.returnID = aId;
    menu.items.AppendElement(item);
  };

  if (aAboutReturnID != 0) {
    addAction("About BlueFox...", "?", aAboutReturnID);
  }
  addAction("About MUI...", nullptr, kMuiIdAboutMUI);
  {
    MorphOSMUIMenuItem sep;
    sep.kind = MorphOSMUIMenuItem::Kind::Separator;
    menu.items.AppendElement(sep);
  }
  addAction("Hide", nullptr, kMuiIdHide);
  addAction("Quit", "Q", MUIV_Application_ReturnID_Quit);

  return CreateMuiTopMenuObj(menu, aStringPool);
}

static Boopsiobject*
BuildSettingsMenu(uint32_t aPreferencesReturnID,
                  nsTArray<char*>* aStringPool)
{
  MorphOSMUITopMenu menu;
  menu.title.AssignLiteral("Settings");

  if (aPreferencesReturnID != 0) {
    MorphOSMUIMenuItem prefs;
    prefs.kind = MorphOSMUIMenuItem::Kind::Item;
    prefs.label.AssignLiteral("Preferences...");
    prefs.shortcut.AssignLiteral(",");
    prefs.commandString = false;
    prefs.returnID = aPreferencesReturnID;
    menu.items.AppendElement(prefs);
  }

  MorphOSMUIMenuItem muiItem;
  muiItem.kind = MorphOSMUIMenuItem::Kind::Item;
  muiItem.label.AssignLiteral("MUI...");
  muiItem.returnID = kMuiIdMuiSettings;
  menu.items.AppendElement(muiItem);

  return CreateMuiTopMenuObj(menu, aStringPool);
}

static Boopsiobject*
CreateDefaultWindowMenustrip(nsTArray<char*>* aStringPool)
{
  struct TagItem stripTags[] = {
    { TAG_DONE, 0 }
  };
  Boopsiobject* strip = MuiNewObj(MUIC_Menustrip, stripTags);
  if (!strip) {
    return nullptr;
  }
  if (Boopsiobject* appMenu = BuildBlueFoxAppMenu(0, aStringPool)) {
    DoMethod(strip, MUIM_Family_AddTail, appMenu);
  }
  if (Boopsiobject* settingsMenu = BuildSettingsMenu(0, aStringPool)) {
    DoMethod(strip, MUIM_Family_AddTail, settingsMenu);
  }
  return strip;
}

static void
ClearMenustripChildren(Boopsiobject* aMenustrip)
{
  while (Boopsiobject* child = reinterpret_cast<Boopsiobject*>(
           DoMethod(aMenustrip, MUIM_Family_GetChild,
                    static_cast<ULONG>(MUIV_Family_GetChild_First), 0))) {
    DoMethod(aMenustrip, MUIM_Family_Remove, child);
    MUI_DisposeObject(child);
  }
}

static void
SyncAreaIntuiTicks(void* aMuiArea, bool aWant)
{
  if (!aMuiArea || !sAreaClass || !sAreaClass->mcc_Class) {
    return;
  }
  auto* areaObj = static_cast<Boopsiobject*>(aMuiArea);
  auto* data = static_cast<BlueFoxAreaData*>(INST_DATA(sAreaClass->mcc_Class, areaObj));
  if (!data->eventHandlerAdded || !_win(areaObj)) {
    return;
  }
  const bool has = (data->ehn.ehn_Events & IDCMP_INTUITICKS) != 0;
  if (has == aWant) {
    return;
  }
  DoMethod(_win(areaObj), MUIM_Window_RemEventHandler, &data->ehn);
  if (aWant) {
    data->ehn.ehn_Events |= IDCMP_INTUITICKS;
  } else {
    data->ehn.ehn_Events &= ~IDCMP_INTUITICKS;
  }
  DoMethod(_win(areaObj), MUIM_Window_AddEventHandler, &data->ehn);
}

static bool
DispatchPendingActions()
{
  if (!sPendingActions || sPendingActions->IsEmpty()) {
    return false;
  }
  nsTArray<DeferredWindowAction> actions;
  actions.SwapElements(*sPendingActions);
  bool hadRealEvent = false;

  for (size_t i = 0; i < actions.Length(); ++i) {
    DeferredWindowAction& act = actions[i];
    RefPtr<nsWindow> win = nsWindow::FindWindowByPtr(act.window);
    if (!win) {
      continue;
    }
    switch (act.kind) {
      case DeferredWindowAction::Kind::CloseRequest:
        win->OnMUICloseRequest();
        hadRealEvent = true;
        break;
      case DeferredWindowAction::Kind::Activate:
        win->OnMUIActivate(act.active);
        if (nsWindow::FindWindowByPtr(act.window) && win->GetMUIWindow()) {
          SyncAreaIntuiTicks(win->GetMUIArea(), win->IsMouseInside());
        }
        hadRealEvent = true;
        break;
      case DeferredWindowAction::Kind::AmbientDrop:
        win->HandleAmbientDrop(act.left, act.top, act.paths);
        hadRealEvent = true;
        break;
      case DeferredWindowAction::Kind::IDCMP: {
        const bool wasInside = win->IsMouseInside();
        win->OnIDCMPMessage(&act.imsg);
        const bool isInside = win->IsMouseInside();
        if (nsWindow::FindWindowByPtr(act.window) && win->GetMUIWindow()) {
          SyncAreaIntuiTicks(win->GetMUIArea(), isInside);
        }
        if (act.imsg.Class != IDCMP_INTUITICKS || isInside != wasInside) {
          hadRealEvent = true;
        }
        break;
      }
      case DeferredWindowAction::Kind::Resized:
        win->OnMUIResized(act.left, act.top, act.width, act.height);
        hadRealEvent = true;
        break;
      case DeferredWindowAction::Kind::ChangeWindow:
        win->OnMUIChangeWindow(act.left, act.top, act.width, act.height);
        hadRealEvent = true;
        break;
      case DeferredWindowAction::Kind::ShowNotify:
        win->OnMUIShowNotify();
        if (nsWindow::FindWindowByPtr(act.window) && win->GetMUIWindow()) {
          SyncAreaIntuiTicks(win->GetMUIArea(), win->IsMouseInside());
        }
        hadRealEvent = true;
        break;
    }
  }
  return hadRealEvent;
}

static void
UpdateDropObject()
{
  if (!sApp) {
    return;
  }
  Boopsiobject* dropObj = nullptr;
  if (sWindows && !sWindows->IsEmpty()) {
    dropObj = (*sWindows)[0].win;
  }
  SetAttrs(sApp, MUIA_Application_DropObject,
           reinterpret_cast<ULONG>(dropObj), TAG_DONE);
}

} // namespace

/* static */ bool
MorphOSMUI::Init(const MorphOSMUIEventCallbacks& aCallbacks)
{
  if (sApp) {
    return true;
  }

  if (MorphOSEnvValueIsOne(getenv("MOZ_MORPHOS_NO_MUI"))) {
    return false;
  }

  sCallbacks = aCallbacks;

  sMUIMasterBase = OpenLibrary(reinterpret_cast<CONST_STRPTR>(MUIMASTER_NAME), 19);
  if (!sMUIMasterBase) {
    return false;
  }

  sAreaClass = MUI_CreateCustomClass(nullptr,
                                     const_cast<char*>(MUIC_Area),
                                     nullptr,
                                     sizeof(BlueFoxAreaData),
                                     &sBlueFoxAreaGate);
  if (!sAreaClass) {
    CloseLibrary(sMUIMasterBase);
    sMUIMasterBase = nullptr;
    return false;
  }

  if (IconBase) {
    sDiskObject = GetDiskObject(const_cast<STRPTR>("PROGDIR:BlueFox"));
    if (!sDiskObject) {
      sDiskObject = GetDiskObject(const_cast<STRPTR>("PROGDIR:RunBlueFox"));
    }
  }

  static struct NewMenu sAppMenu[] = {
    { NM_TITLE, const_cast<STRPTR>("BlueFox"),          nullptr, 0, 0, nullptr },
    { NM_ITEM,  const_cast<STRPTR>("About MUI..."),     nullptr, 0, 0, reinterpret_cast<APTR>(kMuiIdAboutMUI) },
    { NM_ITEM,  reinterpret_cast<STRPTR>(NM_BARLABEL),  nullptr, 0, 0, nullptr },
    { NM_ITEM,  const_cast<STRPTR>("Hide"),             nullptr, 0, 0, reinterpret_cast<APTR>(kMuiIdHide) },
    { NM_ITEM,  const_cast<STRPTR>("Quit"),             const_cast<STRPTR>("Q"), 0, 0, reinterpret_cast<APTR>(MUIV_Application_ReturnID_Quit) },
    { NM_TITLE, const_cast<STRPTR>("Settings"),         nullptr, 0, 0, nullptr },
    { NM_ITEM,  const_cast<STRPTR>("MUI..."),           nullptr, 0, 0, reinterpret_cast<APTR>(kMuiIdMuiSettings) },
    { NM_END,   nullptr,                                nullptr, 0, 0, nullptr }
  };

  ULONG menuParams[2] = { reinterpret_cast<ULONG>(sAppMenu), 0 };
  Boopsiobject* menustrip = MUI_MakeObjectA(MUIO_MenustripNM, menuParams);

  struct TagItem appTags[] = {
    { MUIA_Application_Title,
      reinterpret_cast<ULONG>("BlueFox") },
    { MUIA_Application_Version,
      reinterpret_cast<ULONG>("$VER: BlueFox " MOZ_APP_UA_VERSION " (02.12.2026)") },
    { MUIA_Application_Copyright,
      reinterpret_cast<ULONG>("BlueFox for MorphOS") },
    { MUIA_Application_Author,
      reinterpret_cast<ULONG>("BlueFox for MorphOS") },
    { MUIA_Application_Description,
      reinterpret_cast<ULONG>("Native PowerPC web browser for MorphOS") },
    { MUIA_Application_Base,
      reinterpret_cast<ULONG>("BLUEFOX") },
    { MUIA_Application_SingleTask, FALSE },
    { MUIA_Application_UseCommodities, TRUE },
    { MUIA_Application_UseRexx, TRUE },
    { MUIA_Application_UseScreenNotify, TRUE },
    { sDiskObject ? MUIA_Application_DiskObject : TAG_IGNORE,
      reinterpret_cast<ULONG>(sDiskObject) },
    { MUIA_Application_Commands,
      reinterpret_cast<ULONG>(sRexxCommands) },
    { MUIA_Application_RexxHook,
      reinterpret_cast<ULONG>(&sRexxHook) },
    { menustrip ? MUIA_Application_Menustrip : TAG_IGNORE,
      reinterpret_cast<ULONG>(menustrip) },
    { TAG_DONE, 0 }
  };

  sApp = MuiNewObj(MUIC_Application, appTags);
  if (!sApp) {
    if (menustrip) {
      MUI_DisposeObject(menustrip);
    }
    if (sDiskObject && IconBase) {
      FreeDiskObject(sDiskObject);
      sDiskObject = nullptr;
    }
    MUI_DeleteCustomClass(sAreaClass);
    sAreaClass = nullptr;
    CloseLibrary(sMUIMasterBase);
    sMUIMasterBase = nullptr;
    return false;
  }

  if (!sWindows) {
    sWindows = new nsTArray<TrackedWindow>();
  }
  if (!sDeferredDisposeWindows) {
    sDeferredDisposeWindows = new nsTArray<DeferredDisposeWindow>();
  }
  if (!sPendingRexx) {
    sPendingRexx = new nsTArray<MorphOSMUIRexxCommand>();
  }
  if (!sPendingActions) {
    sPendingActions = new nsTArray<DeferredWindowAction>();
  }
  sDeferredReturnIds = new nsTArray<ULONG>();
  sLastWaitSignals = 0;
  sSignalsStale = true;

  DoMethod(sApp, MUIM_Notify, MUIA_Application_Iconified, TRUE,
           sApp, 2, MUIM_Application_ReturnID, kMuiIdIconifiedTrue);
  DoMethod(sApp, MUIM_Notify, MUIA_Application_Iconified, FALSE,
           sApp, 2, MUIM_Application_ReturnID, kMuiIdIconifiedFalse);

  return true;
}

/* static */ void
MorphOSMUI::Shutdown()
{
  // Flush any deferred window disposals before tearing down Application.mui.
  sMuiDispatchDepth = 0;
  DrainDeferredDisposes();

  // Keep any remaining window menu string pools alive until after
  // MUI_DisposeObject(sApp) disposes those windows' menustrips.
  nsTArray<nsTArray<char*>*> remainingMenuPools;
  if (sWindows) {
    for (size_t i = 0; i < sWindows->Length(); ++i) {
      if ((*sWindows)[i].menuStrings) {
        remainingMenuPools.AppendElement((*sWindows)[i].menuStrings);
        (*sWindows)[i].menuStrings = nullptr;
      }
    }
  }

  delete sPendingActions;
  sPendingActions = nullptr;
  delete sDeferredReturnIds;
  sDeferredReturnIds = nullptr;
  delete sPendingRexx;
  sPendingRexx = nullptr;
  delete sWindows;
  sWindows = nullptr;
  delete sDeferredDisposeWindows;
  sDeferredDisposeWindows = nullptr;
  sLastActiveWindow = nullptr;
  sLastWaitSignals = 0;
  sSignalsStale = false;

  if (sApp) {
    MUI_DisposeObject(sApp);
    sApp = nullptr;
  }

  for (size_t i = 0; i < remainingMenuPools.Length(); ++i) {
    FreeMenuStrings(remainingMenuPools[i]);
  }

  // DiskObject must be freed strictly after Application.mui is disposed.
  if (sDiskObject) {
    if (IconBase) {
      FreeDiskObject(sDiskObject);
    }
    sDiskObject = nullptr;
  }

  if (sAreaClass) {
    MUI_DeleteCustomClass(sAreaClass);
    sAreaClass = nullptr;
  }

  if (sMUIMasterBase) {
    CloseLibrary(sMUIMasterBase);
    sMUIMasterBase = nullptr;
  }

  sCallbacks = MorphOSMUIEventCallbacks();
  sMenuActionHandler = nullptr;
}

/* static */ bool
MorphOSMUI::IsActive()
{
  return sApp != nullptr && sMUIMasterBase != nullptr;
}

/* static */ void*
MorphOSMUI::GetApplication()
{
  return sApp;
}

/* static */ bool
MorphOSMUI::IsIconified()
{
  if (!sApp) {
    return false;
  }
  ULONG iconified = FALSE;
  GetAttr(MUIA_Application_Iconified, sApp, &iconified);
  return iconified != FALSE;
}

/* static */ void
MorphOSMUI::SetIconified(bool aIconified)
{
  if (!sApp || IsIconified() == aIconified) {
    return;
  }
  SetAttrs(sApp, MUIA_Application_Iconified, aIconified ? TRUE : FALSE, TAG_DONE);
  InvalidateSignals();
}

/* static */ void
MorphOSMUI::SetMenuActionHandler(void (*aHandler)(uint32_t aReturnID))
{
  sMenuActionHandler = aHandler;
}

/* static */ bool
MorphOSMUI::SetWindowMenus(void* aMuiWindow,
                           const nsTArray<MorphOSMUITopMenu>& aMiddleMenus,
                           const MorphOSMUITopMenu* aHelpMenu,
                           uint32_t aAboutReturnID,
                           uint32_t aPreferencesReturnID)
{
  if (!sApp || !aMuiWindow || !sWindows || sMuiDispatchDepth > 0) {
    return false;
  }

  auto* targetWin = static_cast<Boopsiobject*>(aMuiWindow);
  TrackedWindow* entry = nullptr;
  for (size_t i = 0; i < sWindows->Length(); ++i) {
    if ((*sWindows)[i].win == targetWin) {
      entry = &(*sWindows)[i];
      break;
    }
  }
  if (!entry || !entry->menustrip) {
    return false;
  }

  Boopsiobject* menustrip = entry->menustrip;
  // MUIM_Menustrip_InitChange returns void (0) on MorphOS MUI 5.
  DoMethod(menustrip, MUIM_Menustrip_InitChange);

  auto* newPool = new nsTArray<char*>();
  ClearMenustripChildren(menustrip);

  // Order per MorphOS UI guidelines:
  //   BlueFox | <browser menus> | Settings | Help?
  if (Boopsiobject* appMenu = BuildBlueFoxAppMenu(aAboutReturnID, newPool)) {
    DoMethod(menustrip, MUIM_Family_AddTail, appMenu);
  }
  for (size_t i = 0; i < aMiddleMenus.Length(); ++i) {
    if (Boopsiobject* m = CreateMuiTopMenuObj(aMiddleMenus[i], newPool)) {
      DoMethod(menustrip, MUIM_Family_AddTail, m);
    }
  }
  if (Boopsiobject* settingsMenu =
        BuildSettingsMenu(aPreferencesReturnID, newPool)) {
    DoMethod(menustrip, MUIM_Family_AddTail, settingsMenu);
  }
  if (aHelpMenu) {
    if (Boopsiobject* helpMenu = CreateMuiTopMenuObj(*aHelpMenu, newPool)) {
      DoMethod(menustrip, MUIM_Family_AddTail, helpMenu);
    }
  }

  DoMethod(menustrip, MUIM_Menustrip_ExitChange);

  nsTArray<char*>* oldPool = entry->menuStrings;
  entry->menuStrings = newPool;
  FreeMenuStrings(oldPool);
  return true;
}

/* static */ void
MorphOSMUI::ResetWindowMenus(void* aMuiWindow)
{
  nsTArray<MorphOSMUITopMenu> empty;
  SetWindowMenus(aMuiWindow, empty, nullptr, 0, 0);
}

/* static */ bool
MorphOSMUI::AreSignalsStale()
{
  return sSignalsStale;
}

/* static */ bool
MorphOSMUI::Pump(uint32_t* aIOSignals)
{
  if (!sApp) {
    if (aIOSignals) {
      *aIOSignals = 0;
    }
    return false;
  }

  const uint32_t before = sEventCounter;
  ULONG sigs = (aIOSignals && !sSignalsStale)
    ? static_cast<ULONG>(*aIOSignals) : 0;

  for (int pass = 0; pass < 4 && sApp; ++pass) {
    nsTArray<ULONG> pendingReturnIds;
    // Process commands consumed by a modal ahead of later MUI input.
    pendingReturnIds.SwapElements(*sDeferredReturnIds);
    {
      MuiDispatchGuard guard;
      int zeroTries = 0;
      for (;;) {
        const bool hadSignals = (sigs != 0);
        const ULONG id = DoMethod(sApp, MUIM_Application_NewInput, &sigs);
        if (id != 0) {
          ++sEventCounter;
          pendingReturnIds.AppendElement(id);
          sigs = 0;
          zeroTries = 0;
          continue;
        }
        if (sigs != 0 || !hadSignals || ++zeroTries >= 2) {
          break;
        }
      }
    }

    if (sigs != 0) {
      sLastWaitSignals = sigs;
      sSignalsStale = false;
    } else if (sApp && !sSignalsStale) {
      // Preserve last known MUI wait mask so Wait() never drops MUI signals.
      sigs = sLastWaitSignals;
    }

    for (size_t i = 0; i < pendingReturnIds.Length() && sApp; ++i) {
      HandleReturnID(pendingReturnIds[i]);
    }

    if (DispatchPendingActions()) {
      ++sEventCounter;
    }

    const bool hasMoreActions = sPendingActions && !sPendingActions->IsEmpty();
    if (!sSignalsStale && !hasMoreActions) {
      break;
    }
    // A ReturnID or action opened/closed/iconified a window: re-query MUI so
    // *aIOSignals reflects the new live signal mask and follow-up notifications
    // (such as Iconified=FALSE and ShowNotify) drain immediately.
    sigs = 0;
  }

  if (aIOSignals) {
    *aIOSignals = static_cast<uint32_t>(sApp ? sLastWaitSignals : 0);
  }

  return sEventCounter != before;
}

/* static */ void
MorphOSMUI::TakePendingRexxCommands(nsTArray<MorphOSMUIRexxCommand>& aOut)
{
  aOut.Clear();
  if (sPendingRexx) {
    aOut.SwapElements(*sPendingRexx);
  }
}

/* static */ bool
MorphOSMUI::CreateWindow(const MorphOSMUIWindowConfig& aConfig,
                         void** aOutMuiWindow,
                         void** aOutMuiArea)
{
  if (aOutMuiWindow) {
    *aOutMuiWindow = nullptr;
  }
  if (aOutMuiArea) {
    *aOutMuiArea = nullptr;
  }
  if (!sApp || !sAreaClass || !aConfig.owner) {
    return false;
  }

  struct TagItem areaTags[] = {
    { MUIA_FillArea, FALSE },
    { MUIA_Frame, MUIV_Frame_None },
    { MUIA_ContextMenu, TRUE },
    { MUIA_BlueFoxArea_Owner, reinterpret_cast<ULONG>(aConfig.owner) },
    { MUIA_BlueFoxArea_MinWidth, static_cast<ULONG>(std::max<int32_t>(1, aConfig.minWidth)) },
    { MUIA_BlueFoxArea_MinHeight, static_cast<ULONG>(std::max<int32_t>(1, aConfig.minHeight)) },
    { MUIA_BlueFoxArea_DefWidth, static_cast<ULONG>(std::max<int32_t>(1, aConfig.width)) },
    { MUIA_BlueFoxArea_DefHeight, static_cast<ULONG>(std::max<int32_t>(1, aConfig.height)) },
    { TAG_DONE, 0 }
  };

  Boopsiobject* area = reinterpret_cast<Boopsiobject*>(
    NewObjectA(sAreaClass->mcc_Class, nullptr, areaTags));
  if (!area) {
    return false;
  }

  struct TagItem groupTags[] = {
    { MUIA_Group_Spacing, 0 },
    { MUIA_InnerLeft, 0 },
    { MUIA_InnerTop, 0 },
    { MUIA_InnerRight, 0 },
    { MUIA_InnerBottom, 0 },
    { MUIA_Group_Child, reinterpret_cast<ULONG>(area) },
    { TAG_DONE, 0 }
  };

  Boopsiobject* rootGroup = MuiNewObj(MUIC_Group, groupTags);
  if (!rootGroup) {
    MUI_DisposeObject(area);
    return false;
  }

  auto* menuStrings = new nsTArray<char*>();
  Boopsiobject* menustrip = CreateDefaultWindowMenustrip(menuStrings);
  if (!menustrip) {
    FreeMenuStrings(menuStrings);
    menuStrings = nullptr;
  }

  const ULONG leftTag = aConfig.hasInitialPos
    ? static_cast<ULONG>(aConfig.left)
    : static_cast<ULONG>(MUIV_Window_LeftEdge_Centered);
  const ULONG topTag = aConfig.hasInitialPos
    ? static_cast<ULONG>(aConfig.top)
    : static_cast<ULONG>(MUIV_Window_TopEdge_Centered);

  struct TagItem winTags[] = {
    { MUIA_Window_Title,
      reinterpret_cast<ULONG>(aConfig.title ? aConfig.title : "BlueFox") },
    { MUIA_Window_ScreenTitle,
      reinterpret_cast<ULONG>("BlueFox " MOZ_APP_UA_VERSION) },
    { aConfig.windowID ? MUIA_Window_ID : TAG_IGNORE,
      static_cast<ULONG>(aConfig.windowID) },
    { aConfig.refWindow ? MUIA_Window_RefWindow : TAG_IGNORE,
      reinterpret_cast<ULONG>(aConfig.refWindow) },
    { menustrip ? MUIA_Window_Menustrip : TAG_IGNORE,
      reinterpret_cast<ULONG>(menustrip) },
    { aConfig.disableCloseKey ? MUIA_Window_DisableKeys : TAG_IGNORE,
      static_cast<ULONG>(MUIKEYF_WINDOW_CLOSE) },
    { MUIA_Window_LeftEdge, leftTag },
    { MUIA_Window_TopEdge, topTag },
    { MUIA_Window_Width, static_cast<ULONG>(MUIV_Window_Width_Default) },
    { MUIA_Window_Height, static_cast<ULONG>(MUIV_Window_Height_Default) },
    { MUIA_Window_CloseGadget, static_cast<ULONG>(aConfig.closeGadget ? TRUE : FALSE) },
    { MUIA_Window_DepthGadget, static_cast<ULONG>(aConfig.depthGadget ? TRUE : FALSE) },
    { MUIA_Window_DragBar, static_cast<ULONG>(aConfig.dragBar ? TRUE : FALSE) },
    { MUIA_Window_SizeGadget, static_cast<ULONG>(aConfig.sizeGadget ? TRUE : FALSE) },
    { MUIA_Window_AppWindow, static_cast<ULONG>(aConfig.appWindow ? TRUE : FALSE) },
    { MUIA_Window_RootObject, reinterpret_cast<ULONG>(rootGroup) },
    { MUIA_Window_DefaultObject, reinterpret_cast<ULONG>(area) },
    { MUIA_UserData, reinterpret_cast<ULONG>(aConfig.owner) },
    { TAG_DONE, 0 }
  };

  Boopsiobject* win = MuiNewObj(MUIC_Window, winTags);
  if (!win) {
    if (menustrip) {
      MUI_DisposeObject(menustrip);
    }
    FreeMenuStrings(menuStrings);
    MUI_DisposeObject(rootGroup);
    return false;
  }

  DoMethod(sApp, OM_ADDMEMBER, win);
  if (sWindows) {
    TrackedWindow entry;
    entry.win = win;
    entry.refWin = static_cast<Boopsiobject*>(aConfig.refWindow);
    entry.menustrip = menustrip;
    entry.menuStrings = menuStrings;
    sWindows->AppendElement(entry);
  } else {
    FreeMenuStrings(menuStrings);
  }
  if (aConfig.appWindow) {
    UpdateDropObject();
  }
  InvalidateSignals();

  DoMethod(win, MUIM_Notify, MUIA_Window_CloseRequest, TRUE,
           win, 2, MUIM_CallHook, &sWindowCloseHook);
  DoMethod(win, MUIM_Notify, MUIA_Window_Activate, MUIV_EveryTime,
           win, 3, MUIM_CallHook, &sWindowActivateHook, MUIV_TriggerValue);
  if (aConfig.appWindow) {
    DoMethod(win, MUIM_Notify, MUIA_AppMessage, MUIV_EveryTime,
             win, 3, MUIM_CallHook, &sAppMessageHook, MUIV_TriggerValue);
  }

  if (aOutMuiWindow) {
    *aOutMuiWindow = win;
  }
  if (aOutMuiArea) {
    *aOutMuiArea = area;
  }
  return true;
}

/* static */ void
MorphOSMUI::DestroyWindow(void* aMuiWindow, void* aMuiArea)
{
  if (!aMuiWindow) {
    return;
  }

  auto* win = static_cast<Boopsiobject*>(aMuiWindow);
  auto* area = static_cast<Boopsiobject*>(aMuiArea);

  // Detach owner pointers before closing so MUIM_Hide/notifications cannot
  // call back into a dying nsWindow.
  SetAttrs(win, MUIA_UserData, 0, TAG_DONE);
  if (area) {
    DoMethod(area, MUIM_BlueFoxArea_Detach);
  }

  if (sLastActiveWindow == win) {
    sLastActiveWindow = nullptr;
  }

  // Clear any stale MUIA_Window_RefWindow pointers targeting this window.
  nsTArray<char*>* menuStrings = nullptr;
  if (sWindows) {
    for (size_t i = 0; i < sWindows->Length();) {
      if ((*sWindows)[i].win == win) {
        menuStrings = (*sWindows)[i].menuStrings;
        sWindows->RemoveElementAt(i);
        continue;
      }
      if ((*sWindows)[i].refWin == win) {
        SetAttrs((*sWindows)[i].win, MUIA_Window_RefWindow, 0, TAG_DONE);
        (*sWindows)[i].refWin = nullptr;
      }
      ++i;
    }
  }

  if (sApp) {
    UpdateDropObject();
  }

  // Never dispose a Window.mui while MUI's dispatcher is still on the stack.
  if (sMuiDispatchDepth > 0 && sDeferredDisposeWindows) {
    DeferredDisposeWindow deferred;
    deferred.win = win;
    deferred.menuStrings = menuStrings;
    sDeferredDisposeWindows->AppendElement(deferred);
    return;
  }

  if (sApp) {
    SetAttrs(win, MUIA_Window_Open, FALSE, TAG_DONE);
    DoMethod(sApp, OM_REMMEMBER, win);
  }

  if (sMUIMasterBase) {
    MUI_DisposeObject(win);
  }
  FreeMenuStrings(menuStrings);
  InvalidateSignals();
}

/* static */ void
MorphOSMUI::SetWindowOpen(void* aMuiWindow, bool aOpen)
{
  if (!aMuiWindow) {
    return;
  }
  SetAttrs(static_cast<Boopsiobject*>(aMuiWindow),
           MUIA_Window_Open, aOpen ? TRUE : FALSE, TAG_DONE);
  InvalidateSignals();
}

/* static */ bool
MorphOSMUI::IsWindowOpen(void* aMuiWindow)
{
  if (!aMuiWindow) {
    return false;
  }
  ULONG open = FALSE;
  GetAttr(MUIA_Window_Open, static_cast<Boopsiobject*>(aMuiWindow), &open);
  return open != FALSE;
}

/* static */ void
MorphOSMUI::SetWindowTitle(void* aMuiWindow, const char* aTitle)
{
  if (!aMuiWindow) {
    return;
  }
  SetAttrs(static_cast<Boopsiobject*>(aMuiWindow),
           MUIA_Window_Title,
           reinterpret_cast<ULONG>(aTitle ? aTitle : ""),
           TAG_DONE);
}

/* static */ void
MorphOSMUI::SetWindowSleep(void* aMuiWindow, bool aSleep)
{
  if (!aMuiWindow) {
    return;
  }
  SetAttrs(static_cast<Boopsiobject*>(aMuiWindow),
           MUIA_Window_Sleep, aSleep ? TRUE : FALSE, TAG_DONE);
}

/* static */ void
MorphOSMUI::SetAreaConstraints(void* aMuiArea,
                               int32_t aMinW, int32_t aMinH,
                               int32_t aDefW, int32_t aDefH)
{
  if (!aMuiArea) {
    return;
  }
  struct MUIP_BlueFoxArea_SetLimits msg = {
    MUIM_BlueFoxArea_SetLimits, aMinW, aMinH, aDefW, aDefH
  };
  DoMethodA(static_cast<Boopsiobject*>(aMuiArea), reinterpret_cast<Msg>(&msg));
}

/* static */ bool
MorphOSMUI::GetAreaRect(void* aMuiArea,
                        int32_t* aLeft, int32_t* aTop,
                        int32_t* aWidth, int32_t* aHeight)
{
  if (!aMuiArea) {
    return false;
  }
  struct MUIP_BlueFoxArea_GetRect msg = {
    MUIM_BlueFoxArea_GetRect, aLeft, aTop, aWidth, aHeight
  };
  return DoMethodA(static_cast<Boopsiobject*>(aMuiArea),
                   reinterpret_cast<Msg>(&msg)) != FALSE;
}

/* static */ void
MorphOSMUI::RedrawArea(void* aMuiArea, bool aFullObject)
{
  if (!aMuiArea || !sMUIMasterBase) {
    return;
  }
  MUI_Redraw(static_cast<Boopsiobject*>(aMuiArea),
             aFullObject ? MADF_DRAWOBJECT : MADF_DRAWUPDATE);
}

/* static */ struct Window*
MorphOSMUI::GetIntuitionWindow(void* aMuiWindow)
{
  if (!aMuiWindow) {
    return nullptr;
  }
  ULONG win = 0;
  GetAttr(MUIA_Window_Window, static_cast<Boopsiobject*>(aMuiWindow), &win);
  return reinterpret_cast<struct Window*>(win);
}

/* static */ struct Screen*
MorphOSMUI::GetIntuitionScreen(void* aMuiWindow)
{
  if (!aMuiWindow) {
    return nullptr;
  }
  ULONG scr = 0;
  GetAttr(MUIA_Window_Screen, static_cast<Boopsiobject*>(aMuiWindow), &scr);
  return reinterpret_cast<struct Screen*>(scr);
}

/* static */ void*
MorphOSMUI::GetActiveOrPrimaryWindow()
{
  if (!sApp || IsIconified()) {
    return nullptr;
  }
  if (sLastActiveWindow && IsWindowOpen(sLastActiveWindow) &&
      GetIntuitionWindow(sLastActiveWindow)) {
    return sLastActiveWindow;
  }
  if (sWindows) {
    for (size_t i = 0; i < sWindows->Length(); ++i) {
      Boopsiobject* win = (*sWindows)[i].win;
      if (IsWindowOpen(win) && GetIntuitionWindow(win)) {
        return win;
      }
    }
  }
  return nullptr;
}

namespace {

static bool sInModalDialog = false;

static bool
IsStrippedControlChar(unsigned char aCh)
{
  return aCh == '\033' || aCh == 0x7F ||
         (aCh < 0x20 && aCh != '\n' && aCh != '\r' && aCh != '\t');
}

static void
StripMuiControlChars(const nsACString& aSrc, nsACString& aOut)
{
  aOut.Truncate();
  const char* p = aSrc.BeginReading();
  const char* end = aSrc.EndReading();
  for (; p < end; ++p) {
    unsigned char ch = static_cast<unsigned char>(*p);
    if (!IsStrippedControlChar(ch)) {
      aOut.Append(*p);
    }
  }
}

static void
TrimTrailingSpaces(nsACString& aOut)
{
  while (!aOut.IsEmpty() && aOut.Last() == ' ') {
    aOut.Truncate(aOut.Length() - 1);
  }
}

static Boopsiobject*
CreateMuiStringInput(const nsCString& aValue, bool aSecret)
{
  const ULONG maxLen =
    static_cast<ULONG>(std::max<size_t>(1024, aValue.Length() + 64));
  struct TagItem strTags[] = {
    { MUIA_Frame, MUIV_Frame_String },
    { MUIA_CycleChain, 1 },
    { MUIA_String_MaxLen, maxLen },
    { MUIA_String_Contents, reinterpret_cast<ULONG>(aValue.get()) },
    { aSecret ? MUIA_String_Secret : TAG_IGNORE, TRUE },
    { TAG_DONE, 0 }
  };
  return MuiNewObj(MUIC_String, strTags);
}

} // namespace

/* static */ void
MorphOSMUI::ConvertUTF16ToSystemText(const nsAString& aSrc, nsACString& aOut)
{
  aOut.Truncate();
  if (aSrc.IsEmpty()) {
    return;
  }

  nsAutoString normalized;
  normalized.SetCapacity(aSrc.Length());
  const char16_t* p = aSrc.BeginReading();
  const char16_t* end = aSrc.EndReading();
  for (; p < end; ++p) {
    char16_t ch = *p;
    switch (ch) {
      case 0x2018:
      case 0x2019:
      case 0x201A:
      case 0x2032:
        normalized.Append(char16_t('\''));
        break;
      case 0x201C:
      case 0x201D:
      case 0x201E:
      case 0x2033:
        normalized.Append(char16_t('"'));
        break;
      case 0x2010:
      case 0x2011:
      case 0x2012:
      case 0x2013:
      case 0x2014:
      case 0x2015:
      case 0x2212:
        normalized.Append(char16_t('-'));
        break;
      case 0x2026:
        normalized.AppendLiteral("...");
        break;
      case 0x2022:
      case 0x2023:
        normalized.Append(char16_t('*'));
        break;
      case 0x00A0:
      case 0x2002:
      case 0x2003:
      case 0x2004:
      case 0x2005:
      case 0x2006:
      case 0x2007:
      case 0x2008:
      case 0x2009:
      case 0x200A:
      case 0x202F:
      case 0x205F:
        normalized.Append(char16_t(' '));
        break;
      case 0x00AD:
      case 0x200B:
      case 0x200C:
      case 0x200D:
      case 0xFEFF:
        break;
      default:
        if (ch < 0x20 && ch != '\n' && ch != '\r' && ch != '\t') {
          break;
        }
        if (ch == 0x7F) {
          break;
        }
        normalized.Append(ch);
        break;
    }
  }

  nsAutoCString utf8;
  CopyUTF16toUTF8(normalized, utf8);
  nsAutoCString sys;
  NS_MorphOSUTF8ToSystem(utf8, sys);
  StripMuiControlChars(sys, aOut);
}

/* static */ void
MorphOSMUI::WrapSystemText(const nsACString& aSrc, nsACString& aOut,
                           size_t aWrapCols)
{
  aOut.Truncate();
  if (aWrapCols == 0) {
    aWrapCols = 68;
  }

  const char* p = aSrc.BeginReading();
  const char* end = aSrc.EndReading();
  size_t col = 0;
  bool justSoftWrapped = false;

  while (p < end) {
    unsigned char ch = static_cast<unsigned char>(*p);
    if (IsStrippedControlChar(ch)) {
      ++p;
      continue;
    }
    if (ch == '\r') {
      if (p + 1 < end && p[1] == '\n') {
        ++p;
      }
      TrimTrailingSpaces(aOut);
      aOut.Append('\n');
      col = 0;
      justSoftWrapped = false;
      ++p;
      continue;
    }
    if (ch == '\n') {
      TrimTrailingSpaces(aOut);
      aOut.Append('\n');
      col = 0;
      justSoftWrapped = false;
      ++p;
      continue;
    }
    if (ch == ' ' || ch == '\t') {
      if (justSoftWrapped) {
        ++p;
        continue;
      }
      if (col >= aWrapCols) {
        TrimTrailingSpaces(aOut);
        aOut.Append('\n');
        col = 0;
        justSoftWrapped = true;
      } else {
        aOut.Append(' ');
        ++col;
      }
      ++p;
      continue;
    }

    const char* wordStart = p;
    while (p < end) {
      unsigned char wch = static_cast<unsigned char>(*p);
      if (wch == ' ' || wch == '\t' || wch == '\n' || wch == '\r' ||
          IsStrippedControlChar(wch)) {
        break;
      }
      ++p;
    }
    size_t wordLen = static_cast<size_t>(p - wordStart);
    justSoftWrapped = false;
    if (col > 0 && col + wordLen > aWrapCols) {
      TrimTrailingSpaces(aOut);
      aOut.Append('\n');
      col = 0;
    }
    // Hard-break unspaced tokens (e.g. long URLs) without emitting a spurious
    // blank line when wordLen is an exact multiple of aWrapCols.
    while (wordLen > aWrapCols) {
      aOut.Append(wordStart, aWrapCols);
      aOut.Append('\n');
      wordStart += aWrapCols;
      wordLen -= aWrapCols;
      col = 0;
    }
    if (wordLen > 0) {
      aOut.Append(wordStart, wordLen);
      col += wordLen;
    }
  }
  TrimTrailingSpaces(aOut);
}

/* static */ bool
MorphOSMUI::NeedsScrollableMessage(const MorphOSMUIModalConfig& aCfg)
{
  return aCfg.body.Length() > 60 || aCfg.body.FindCharInSet("\r\n") != kNotFound ||
         (aCfg.title.Length() > 60 && aCfg.title.Find("://") != kNotFound);
}

/* static */ bool
MorphOSMUI::CanRunModalDialog()
{
  return IsActive() && !IsIconified() && sMuiDispatchDepth == 0 && !sInModalDialog;
}

/* static */ bool
MorphOSMUI::RunModalDialog(const MorphOSMUIModalConfig& aCfg,
                           MorphOSMUIModalResult* aOut)
{
  if (!aOut || !CanRunModalDialog() || aCfg.buttons.IsEmpty()) {
    return false;
  }

  sInModalDialog = true;
  auto clearModalGuard = [&]() { sInModalDialog = false; };

  nsAutoCString safeTitle;
  StripMuiControlChars(aCfg.title, safeTitle);
  if (safeTitle.IsEmpty()) {
    safeTitle.AssignLiteral("BlueFox");
  }

  nsAutoCString safeBody;
  StripMuiControlChars(aCfg.body, safeBody);
  safeBody.ReplaceSubstring("\r\n", "\n");
  safeBody.ReplaceChar('\r', '\n');
  const bool hasOrigin = safeTitle.Find("://") != kNotFound;
  const bool scrollMessage = NeedsScrollableMessage(aCfg);
  // Gecko puts the requesting origin in the title, which Intuition may clip.
  if (hasOrigin) {
    if (!safeBody.IsEmpty()) {
      safeBody.InsertLiteral("\n\n", 0);
    }
    safeBody.Insert(safeTitle, 0);
  }

  nsAutoCString safeLabel1;
  nsAutoCString safeLabel2;
  nsAutoCString safeCheckLabel;
  if (aCfg.hasInput1) {
    StripMuiControlChars(aCfg.inputLabel1, safeLabel1);
  }
  if (aCfg.hasInput2) {
    StripMuiControlChars(aCfg.inputLabel2, safeLabel2);
  }
  if (aCfg.hasCheck) {
    WrapSystemText(aCfg.checkLabel, safeCheckLabel, 68);
  }

  nsTArray<nsCString> safeButtons;
  safeButtons.SetCapacity(aCfg.buttons.Length());
  for (size_t i = 0; i < aCfg.buttons.Length(); ++i) {
    nsAutoCString b;
    StripMuiControlChars(aCfg.buttons[i], b);
    if (b.IsEmpty()) {
      b.AssignLiteral("OK");
    }
    safeButtons.AppendElement(b);
  }

  struct TagItem rootTags[] = {
    { TAG_DONE, 0 }
  };
  Boopsiobject* rootGroup = MuiNewObj(MUIC_Group, rootTags);
  if (!rootGroup) {
    clearModalGuard();
    return false;
  }

  auto failRoot = [&]() -> bool {
    MUI_DisposeObject(rootGroup);
    clearModalGuard();
    return false;
  };

  if (scrollMessage) {
    struct TagItem textTags[] = {
      { MUIA_Frame, MUIV_Frame_ReadList },
      { MUIA_Background, MUII_ReadListBack },
      { MUIA_Floattext_Text, reinterpret_cast<ULONG>(safeBody.get()) },
      { TAG_DONE, 0 }
    };
    Boopsiobject* text = MuiNewObj(MUIC_Floattext, textTags);
    if (!text) {
      return failRoot();
    }
    struct TagItem viewTags[] = {
      { MUIA_Listview_Input, FALSE },
      { MUIA_Listview_List, reinterpret_cast<ULONG>(text) },
      { MUIA_CycleChain, 1 },
      { TAG_DONE, 0 }
    };
    Boopsiobject* view = MuiNewObj(MUIC_Listview, viewTags);
    if (!view) {
      MUI_DisposeObject(text);
      return failRoot();
    }
    DoMethod(rootGroup, OM_ADDMEMBER, view);
  } else if (!safeBody.IsEmpty()) {
    struct TagItem textTags[] = {
      { MUIA_Text_Contents, reinterpret_cast<ULONG>(safeBody.get()) },
      { MUIA_Text_SetMax, FALSE },
      { TAG_DONE, 0 }
    };
    Boopsiobject* text = MuiNewObj(MUIC_Text, textTags);
    if (!text) {
      return failRoot();
    }
    DoMethod(rootGroup, OM_ADDMEMBER, text);
  }

  Boopsiobject* colorAdjust = nullptr;
  if (aCfg.initialRGB >= 0) {
    // MUI uses the full 32-bit range for each color component.
    const ULONG rgb = static_cast<ULONG>(aCfg.initialRGB);
    struct TagItem colorTags[] = {
      { MUIA_CycleChain, 1 },
      { MUIA_Coloradjust_Red, ((rgb >> 16) & 0xff) * 0x01010101UL },
      { MUIA_Coloradjust_Green, ((rgb >> 8) & 0xff) * 0x01010101UL },
      { MUIA_Coloradjust_Blue, (rgb & 0xff) * 0x01010101UL },
      { TAG_DONE, 0 }
    };
    colorAdjust = MuiNewObj(MUIC_Coloradjust, colorTags);
    if (!colorAdjust) {
      return failRoot();
    }
    DoMethod(rootGroup, OM_ADDMEMBER, colorAdjust);
  }

  // Optional 1 or 2 string inputs.
  Boopsiobject* str1 = nullptr;
  Boopsiobject* str2 = nullptr;
  if (aCfg.hasInput1) {
    const bool useLabels = !safeLabel1.IsEmpty() ||
                           (aCfg.hasInput2 && !safeLabel2.IsEmpty());
    Boopsiobject* inputParent = rootGroup;
    if (useLabels) {
      struct TagItem colTags[] = {
        { MUIA_Group_Columns, 2 },
        { TAG_DONE, 0 }
      };
      Boopsiobject* colGroup = MuiNewObj(MUIC_Group, colTags);
      if (!colGroup) {
        return failRoot();
      }
      DoMethod(rootGroup, OM_ADDMEMBER, colGroup);
      inputParent = colGroup;

      ULONG lbl1Args[2] = {
        reinterpret_cast<ULONG>(safeLabel1.get()),
        MUIO_Label_DoubleFrame
      };
      Boopsiobject* lbl1 = MUI_MakeObjectA(MUIO_Label, lbl1Args);
      if (!lbl1) {
        return failRoot();
      }
      DoMethod(inputParent, OM_ADDMEMBER, lbl1);
    }

    str1 = CreateMuiStringInput(aCfg.inputValue1, aCfg.inputSecret1);
    if (!str1) {
      return failRoot();
    }
    DoMethod(inputParent, OM_ADDMEMBER, str1);

    if (aCfg.hasInput2) {
      if (useLabels) {
        ULONG lbl2Args[2] = {
          reinterpret_cast<ULONG>(safeLabel2.get()),
          MUIO_Label_DoubleFrame
        };
        Boopsiobject* lbl2 = MUI_MakeObjectA(MUIO_Label, lbl2Args);
        if (!lbl2) {
          return failRoot();
        }
        DoMethod(inputParent, OM_ADDMEMBER, lbl2);
      }
      str2 = CreateMuiStringInput(aCfg.inputValue2, aCfg.inputSecret2);
      if (!str2) {
        return failRoot();
      }
      DoMethod(inputParent, OM_ADDMEMBER, str2);
    }
  }

  // Optional Select listview.
  Boopsiobject* listObj = nullptr;
  Boopsiobject* listviewObj = nullptr;
  if (aCfg.hasSelect) {
    struct TagItem listTags[] = {
      { MUIA_Frame, MUIV_Frame_InputList },
      { MUIA_List_ConstructHook, static_cast<ULONG>(MUIV_List_ConstructHook_String) },
      { MUIA_List_DestructHook, static_cast<ULONG>(MUIV_List_DestructHook_String) },
      { TAG_DONE, 0 }
    };
    listObj = MuiNewObj(MUIC_List, listTags);
    if (!listObj) {
      return failRoot();
    }

    struct TagItem lvTags[] = {
      { MUIA_Listview_List, reinterpret_cast<ULONG>(listObj) },
      { MUIA_CycleChain, 1 },
      { TAG_DONE, 0 }
    };
    listviewObj = MuiNewObj(MUIC_Listview, lvTags);
    if (!listviewObj) {
      MUI_DisposeObject(listObj);
      return failRoot();
    }
    DoMethod(rootGroup, OM_ADDMEMBER, listviewObj);

    for (size_t i = 0; i < aCfg.selectItems.Length(); ++i) {
      nsAutoCString safeItem;
      StripMuiControlChars(aCfg.selectItems[i], safeItem);
      DoMethod(listObj, MUIM_List_InsertSingle,
               reinterpret_cast<ULONG>(safeItem.get()),
               static_cast<ULONG>(MUIV_List_Insert_Bottom));
    }
    if (!aCfg.selectItems.IsEmpty()) {
      SetAttrs(listObj, MUIA_List_Active, 0, TAG_DONE);
    }
  }

  // Optional native MUI checkbox row (checkmark on left, label on right).
  Boopsiobject* checkObj = nullptr;
  if (aCfg.hasCheck && !safeCheckLabel.IsEmpty()) {
    struct TagItem checkGroupTags[] = {
      { MUIA_Group_Horiz, TRUE },
      { TAG_DONE, 0 }
    };
    Boopsiobject* checkGroup = MuiNewObj(MUIC_Group, checkGroupTags);
    if (!checkGroup) {
      return failRoot();
    }
    DoMethod(rootGroup, OM_ADDMEMBER, checkGroup);

    struct TagItem checkTags[] = {
      { MUIA_Frame, MUIV_Frame_ImageButton },
      { MUIA_InputMode, MUIV_InputMode_Toggle },
      { MUIA_Image_Spec, MUII_CheckMark },
      { MUIA_Background, MUII_ButtonBack },
      { MUIA_Selected, static_cast<ULONG>(aCfg.checkInitial ? TRUE : FALSE) },
      { MUIA_ShowSelState, FALSE },
      { MUIA_CycleChain, 1 },
      { TAG_DONE, 0 }
    };
    checkObj = MuiNewObj(MUIC_Image, checkTags);
    if (!checkObj) {
      return failRoot();
    }
    DoMethod(checkGroup, OM_ADDMEMBER, checkObj);

    struct TagItem checkTextTags[] = {
      { MUIA_Text_Contents, reinterpret_cast<ULONG>(safeCheckLabel.get()) },
      { MUIA_Text_SetMax, FALSE },
      { TAG_DONE, 0 }
    };
    Boopsiobject* checkText = MuiNewObj(MUIC_Text, checkTextTags);
    if (!checkText) {
      return failRoot();
    }
    DoMethod(checkGroup, OM_ADDMEMBER, checkText);
  }

  // Horizontal separator above the equal-width button row.
  {
    ULONG hbarArgs[1] = { 4 };
    if (Boopsiobject* hbar = MUI_MakeObjectA(MUIO_HBar, hbarArgs)) {
      DoMethod(rootGroup, OM_ADDMEMBER, hbar);
    }
  }

  // Equal-width button row (Positive lower-left, Cancel lower-right).
  struct TagItem btnGroupTags[] = {
    { MUIA_Group_Horiz, TRUE },
    { MUIA_Group_SameWidth, TRUE },
    { TAG_DONE, 0 }
  };
  Boopsiobject* btnGroup = MuiNewObj(MUIC_Group, btnGroupTags);
  if (!btnGroup) {
    return failRoot();
  }
  DoMethod(rootGroup, OM_ADDMEMBER, btnGroup);

  Boopsiobject* defaultBtnObj = nullptr;
  const size_t btnCount = safeButtons.Length();
  const ULONG defaultReturnId =
    (aCfg.defaultButton >= 0 &&
     static_cast<size_t>(aCfg.defaultButton) < btnCount)
      ? (kMuiIdModalBtnBase + static_cast<ULONG>(aCfg.defaultButton))
      : kMuiIdModalBtnBase;

  for (size_t i = 0; i < btnCount; ++i) {
    ULONG btnArgs[1] = { reinterpret_cast<ULONG>(safeButtons[i].get()) };
    Boopsiobject* btn = MUI_MakeObjectA(MUIO_Button, btnArgs);
    if (!btn) {
      return failRoot();
    }
    SetAttrs(btn, MUIA_CycleChain, 1, TAG_DONE);
    DoMethod(btnGroup, OM_ADDMEMBER, btn);
    DoMethod(btn, MUIM_Notify, MUIA_Pressed, FALSE, sApp, 2,
             MUIM_Application_ReturnID,
             kMuiIdModalBtnBase + static_cast<ULONG>(i));
    if (static_cast<int32_t>(i) == aCfg.defaultButton) {
      defaultBtnObj = btn;
    }
  }

  // Resolve parent window for MUIA_Window_RefWindow.
  Boopsiobject* refWin = nullptr;
  if (aCfg.refWindow && IsWindowOpen(aCfg.refWindow) &&
      GetIntuitionWindow(aCfg.refWindow)) {
    refWin = static_cast<Boopsiobject*>(aCfg.refWindow);
  } else {
    refWin = static_cast<Boopsiobject*>(GetActiveOrPrimaryWindow());
  }

  // Let default button own Return unless a StringObject takes Acknowledge.
  Boopsiobject* windowDefaultObj = (!str1 && defaultBtnObj) ? defaultBtnObj : nullptr;

  struct TagItem winTags[] = {
    { MUIA_Window_Title, reinterpret_cast<ULONG>(safeTitle.get()) },
    { scrollMessage || aCfg.hasInput1 || aCfg.hasSelect ? MUIA_Window_Width : TAG_IGNORE,
      static_cast<ULONG>(MUIV_Window_Width_Visible(33)) },
    { refWin ? MUIA_Window_RefWindow : TAG_IGNORE, reinterpret_cast<ULONG>(refWin) },
    { MUIA_Window_NoMenus, TRUE },
    { MUIA_Window_RootObject, reinterpret_cast<ULONG>(rootGroup) },
    { windowDefaultObj ? MUIA_Window_DefaultObject : TAG_IGNORE,
      reinterpret_cast<ULONG>(windowDefaultObj) },
    { TAG_DONE, 0 }
  };
  Boopsiobject* dlg = MuiNewObj(MUIC_Window, winTags);
  if (!dlg) {
    return failRoot();
  }

  // Close gadget and Escape both cancel the modal dialog.
  DoMethod(dlg, MUIM_Notify, MUIA_Window_CloseRequest, TRUE, sApp, 2,
           MUIM_Application_ReturnID, kMuiIdModalCancel);

  if (str1 && str2) {
    DoMethod(str1, MUIM_Notify, MUIA_String_Acknowledge, MUIV_EveryTime, dlg, 3,
             MUIM_Set, MUIA_Window_ActiveObject, reinterpret_cast<ULONG>(str2));
    DoMethod(str2, MUIM_Notify, MUIA_String_Acknowledge, MUIV_EveryTime, sApp, 2,
             MUIM_Application_ReturnID, defaultReturnId);
  } else if (str1) {
    DoMethod(str1, MUIM_Notify, MUIA_String_Acknowledge, MUIV_EveryTime, sApp, 2,
             MUIM_Application_ReturnID, defaultReturnId);
  }
  if (listviewObj) {
    DoMethod(listviewObj, MUIM_Notify, MUIA_Listview_DoubleClick, TRUE, sApp, 2,
             MUIM_Application_ReturnID, defaultReturnId);
  }

  DoMethod(sApp, OM_ADDMEMBER, dlg);

  // Sleep all other currently-open application windows (never sApp itself).
  nsTArray<Boopsiobject*> sleptWindows;
  if (sWindows) {
    for (size_t i = 0; i < sWindows->Length(); ++i) {
      Boopsiobject* w = (*sWindows)[i].win;
      if (w && IsWindowOpen(w)) {
        SetAttrs(w, MUIA_Window_Sleep, TRUE, TAG_DONE);
        sleptWindows.AppendElement(w);
      }
    }
  }

  auto unsleepTrackedWindows = [&]() {
    if (!sWindows) {
      return;
    }
    for (size_t i = 0; i < sleptWindows.Length(); ++i) {
      for (size_t j = 0; j < sWindows->Length(); ++j) {
        if ((*sWindows)[j].win == sleptWindows[i]) {
          SetAttrs(sleptWindows[i], MUIA_Window_Sleep, FALSE, TAG_DONE);
          break;
        }
      }
    }
  };

  SetAttrs(dlg, MUIA_Window_Open, TRUE, TAG_DONE);
  if (!IsWindowOpen(dlg)) {
    DoMethod(sApp, OM_REMMEMBER, dlg);
    MUI_DisposeObject(dlg);
    unsleepTrackedWindows();
    InvalidateSignals();
    clearModalGuard();
    return false;
  }

  // Ensure the modal dialog receives keyboard focus (Return/Escape) immediately
  // even if a background tab or page script was active when it opened.
  SetAttrs(dlg, MUIA_Window_Activate, TRUE, TAG_DONE);
  if (struct Window* intuWin = GetIntuitionWindow(dlg)) {
    ActivateWindow(intuWin);
  }

  if (str1) {
    SetAttrs(dlg, MUIA_Window_ActiveObject, reinterpret_cast<ULONG>(str1), TAG_DONE);
  } else if (listviewObj) {
    SetAttrs(dlg, MUIA_Window_ActiveObject, reinterpret_cast<ULONG>(listviewObj), TAG_DONE);
  }

  bool running = true;
  bool gotQuit = false;
  bool gotCtrlC = false;
  int32_t clickedButton = aCfg.cancelButton;
  ULONG sigs = 0;

  while (running) {
    ULONG id = 0;
    {
      ++sMuiDispatchDepth;
      id = DoMethod(sApp, MUIM_Application_NewInput, &sigs);
      --sMuiDispatchDepth;
    }

    if (id == kMuiIdModalCancel) {
      clickedButton = aCfg.cancelButton;
      running = false;
    } else if (id >= kMuiIdModalBtnBase &&
               id < kMuiIdModalBtnBase + btnCount) {
      clickedButton = static_cast<int32_t>(id - kMuiIdModalBtnBase);
      running = false;
    } else if (id == static_cast<ULONG>(MUIV_Application_ReturnID_Quit)) {
      clickedButton = aCfg.cancelButton;
      gotQuit = true;
      running = false;
    } else if (id == kMuiIdIconifiedTrue || id == kMuiIdIconifiedFalse) {
      HandleReturnID(id);
      if (id == kMuiIdIconifiedFalse) {
        SetAttrs(dlg, MUIA_Window_Activate, TRUE, TAG_DONE);
        if (struct Window* intuWin = GetIntuitionWindow(dlg)) {
          WindowToFront(intuWin);
          ActivateWindow(intuWin);
        }
      }
    } else if (id != 0) {
      sDeferredReturnIds->AppendElement(id);
    }

    if (running && id == 0) {
      if (sigs) {
        ULONG got = Wait(sigs | SIGBREAKF_CTRL_C);
        if (got & SIGBREAKF_CTRL_C) {
          clickedButton = aCfg.cancelButton;
          gotCtrlC = true;
          running = false;
          break;
        }
        sigs = got;
      } else if (SetSignal(0, 0) & SIGBREAKF_CTRL_C) {
        clickedButton = aCfg.cancelButton;
        gotCtrlC = true;
        running = false;
      } else {
        Delay(1);
      }
    }
  }

  // Capture dialog state before closing/disposing widgets.
  *aOut = MorphOSMUIModalResult();
  aOut->buttonIndex = clickedButton;
  if (checkObj) {
    ULONG sel = FALSE;
    GetAttr(MUIA_Selected, checkObj, &sel);
    aOut->checked = (sel != FALSE);
  } else {
    aOut->checked = aCfg.checkInitial;
  }
  if (str1) {
    ULONG val = 0;
    GetAttr(MUIA_String_Contents, str1, &val);
    if (val) {
      aOut->input1.Assign(reinterpret_cast<const char*>(val));
    }
  }
  if (str2) {
    ULONG val = 0;
    GetAttr(MUIA_String_Contents, str2, &val);
    if (val) {
      aOut->input2.Assign(reinterpret_cast<const char*>(val));
    }
  }
  if (listObj) {
    LONG active = MUIV_List_Active_Off;
    GetAttr(MUIA_List_Active, listObj, reinterpret_cast<ULONG*>(&active));
    if (active >= 0 && static_cast<size_t>(active) < aCfg.selectItems.Length()) {
      aOut->selectedIndex = static_cast<int32_t>(active);
    }
  }

  if (colorAdjust && clickedButton != aCfg.cancelButton) {
    ULONG red = 0, green = 0, blue = 0;
    GetAttr(MUIA_Coloradjust_Red, colorAdjust, &red);
    GetAttr(MUIA_Coloradjust_Green, colorAdjust, &green);
    GetAttr(MUIA_Coloradjust_Blue, colorAdjust, &blue);
    aOut->rgb = ((red >> 24) << 16) | ((green >> 24) << 8) | (blue >> 24);
  }

  SetAttrs(dlg, MUIA_Window_Open, FALSE, TAG_DONE);
  DoMethod(sApp, OM_REMMEMBER, dlg);
  MUI_DisposeObject(dlg);

  unsleepTrackedWindows();
  DrainDeferredDisposes();
  InvalidateSignals();
  clearModalGuard();

  if (gotCtrlC) {
    Signal(FindTask(nullptr), SIGBREAKF_CTRL_C);
  }
  if (gotQuit && sCallbacks.onQuit) {
    sCallbacks.onQuit();
  }
  return true;
}

} // namespace widget
} // namespace mozilla
