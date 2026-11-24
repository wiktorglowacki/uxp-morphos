/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "mozilla/ModuleUtils.h"

#include "nsAppShell.h"
#include "nsAppShellSingleton.h"
#include "nsClipboard.h"
#include "nsDragServiceMorphOS.h"
#include "nsClipboardHelper.h"
#include "nsHTMLFormatConverter.h"
#include "nsIdleServiceMorphOS.h"
#include "nsLookAndFeel.h"
#include "nsScreenManagerMorphOS.h"
#include "nsSound.h"
#include "nsTransferable.h"
#include "nsWidgetsCID.h"
#include "nsWindow.h"

// M4: window, child window, app shell, screen manager, idle service and the
// nsSound stub.  M6 adds the clipboard family: the in-process nsClipboard
// (no clipboard.device yet), plus the generic transferable, HTML format
// converter and clipboard helper that browser.xul and the editors expect.
NS_GENERIC_FACTORY_CONSTRUCTOR(nsWindow)
NS_GENERIC_FACTORY_SINGLETON_CONSTRUCTOR(nsIdleServiceMorphOS,
                                         nsIdleServiceMorphOS::GetInstance)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsScreenManagerMorphOS)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsSound)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsClipboard)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsDragServiceMorphOS)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsTransferable)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsHTMLFormatConverter)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsClipboardHelper)

NS_DEFINE_NAMED_CID(NS_WINDOW_CID);
NS_DEFINE_NAMED_CID(NS_CHILD_CID);
NS_DEFINE_NAMED_CID(NS_APPSHELL_CID);
NS_DEFINE_NAMED_CID(NS_SCREENMANAGER_CID);
NS_DEFINE_NAMED_CID(NS_IDLE_SERVICE_CID);
NS_DEFINE_NAMED_CID(NS_SOUND_CID);
NS_DEFINE_NAMED_CID(NS_CLIPBOARD_CID);
NS_DEFINE_NAMED_CID(NS_DRAGSERVICE_CID);
NS_DEFINE_NAMED_CID(NS_TRANSFERABLE_CID);
NS_DEFINE_NAMED_CID(NS_HTMLFORMATCONVERTER_CID);
NS_DEFINE_NAMED_CID(NS_CLIPBOARDHELPER_CID);

static const mozilla::Module::CIDEntry kWidgetCIDs[] = {
  { &kNS_WINDOW_CID, false, nullptr, nsWindowConstructor },
  { &kNS_CHILD_CID, false, nullptr, nsWindowConstructor },
  { &kNS_APPSHELL_CID, false, nullptr, nsAppShellConstructor },
  { &kNS_SCREENMANAGER_CID, false, nullptr, nsScreenManagerMorphOSConstructor },
  { &kNS_IDLE_SERVICE_CID, false, nullptr, nsIdleServiceMorphOSConstructor },
  { &kNS_SOUND_CID, false, nullptr, nsSoundConstructor },
  { &kNS_CLIPBOARD_CID, false, nullptr, nsClipboardConstructor,
    mozilla::Module::MAIN_PROCESS_ONLY },
  { &kNS_DRAGSERVICE_CID, false, nullptr, nsDragServiceMorphOSConstructor,
    mozilla::Module::MAIN_PROCESS_ONLY },
  { &kNS_TRANSFERABLE_CID, false, nullptr, nsTransferableConstructor },
  { &kNS_HTMLFORMATCONVERTER_CID, false, nullptr,
    nsHTMLFormatConverterConstructor },
  { &kNS_CLIPBOARDHELPER_CID, false, nullptr, nsClipboardHelperConstructor },
  { nullptr }
};

// do_GetService(NS_APPSHELL_CID) in toolkit/xre/nsEmbedFunctions.cpp and
// do_GetService("@mozilla.org/gfx/screenmanager;1") need the CID -> contract
// mappings; the two "morphos" strings are cosmetic, nothing cross-platform
// looks them up (verified for this tree, see the plan's section 4).  The
// clipboard contract IDs are the standard ones callers hardcode.
static const mozilla::Module::ContractIDEntry kWidgetContracts[] = {
  { "@mozilla.org/widgets/window/morphos;1", &kNS_WINDOW_CID },
  { "@mozilla.org/widget/appshell/morphos;1", &kNS_APPSHELL_CID },
  { "@mozilla.org/gfx/screenmanager;1", &kNS_SCREENMANAGER_CID },
  { "@mozilla.org/widget/idleservice;1", &kNS_IDLE_SERVICE_CID },
  { "@mozilla.org/sound;1", &kNS_SOUND_CID },
  { "@mozilla.org/widget/clipboard;1", &kNS_CLIPBOARD_CID,
    mozilla::Module::MAIN_PROCESS_ONLY },
  { "@mozilla.org/widget/dragservice;1", &kNS_DRAGSERVICE_CID,
    mozilla::Module::MAIN_PROCESS_ONLY },
  { "@mozilla.org/widget/transferable;1", &kNS_TRANSFERABLE_CID },
  { "@mozilla.org/widget/htmlformatconverter;1", &kNS_HTMLFORMATCONVERTER_CID },
  { "@mozilla.org/widget/clipboardhelper;1", &kNS_CLIPBOARDHELPER_CID },
  { nullptr }
};

static void
nsWidgetMorphOSModuleDtor()
{
  nsLookAndFeel::Shutdown();
  nsAppShellShutdown();
}

static const mozilla::Module kWidgetModule = {
  mozilla::Module::kVersion,
  kWidgetCIDs,
  kWidgetContracts,
  nullptr,
  nullptr,
  nsAppShellInit,
  nsWidgetMorphOSModuleDtor
};

NSMODULE_DEFN(nsWidgetMorphOSModule) = &kWidgetModule;
