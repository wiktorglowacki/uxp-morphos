/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "mozilla/ModuleUtils.h"
#include "mozilla/Preferences.h"

#include "nsAlertsServiceMorphOS.h"
#include "nsAppShell.h"
#include "nsAppShellSingleton.h"
#include "nsClipboard.h"
#include "nsClipboardHelper.h"
#include "nsColorPicker.h"
#include "nsComponentManagerUtils.h"
#include "nsDragServiceMorphOS.h"
#include "nsFilePicker.h"
#include "nsHTMLFormatConverter.h"
#include "nsIdleServiceMorphOS.h"
#include "nsLookAndFeel.h"
#include "nsNativeMenuMorphOS.h"
#include "nsPromptServiceMorphOS.h"
#include "nsScreenManagerMorphOS.h"
#include "nsSound.h"
#include "nsToolkitCompsCID.h"
#include "nsTransferable.h"
#include "nsWidgetsCID.h"
#include "nsWindow.h"

#ifdef NS_PRINTING
#include "nsDeviceContextSpecMorphOS.h"
#include "nsPrintOptionsImpl.h"
#include "nsPrintSession.h"
#endif

/* from nsFilePicker.js */
#define XULFILEPICKER_CID \
  { 0x54ae32f8, 0x1dd2, 0x11b2, \
    { 0xa2, 0x09, 0xdf, 0x7c, 0x50, 0x53, 0x70, 0xf8 } }
static NS_DEFINE_CID(kXULFilePickerCID, XULFILEPICKER_CID);

#define NS_MORPHOS_REQUESTER_CID \
  { 0x8f3e4a12, 0x7b5c, 0x4d91, \
    { 0xa4, 0x2e, 0x6c, 0x91, 0x3b, 0x8d, 0x52, 0xe7 } }
static NS_DEFINE_CID(kMorphOSRequesterCID, NS_MORPHOS_REQUESTER_CID);

NS_GENERIC_FACTORY_CONSTRUCTOR(nsWindow)
NS_GENERIC_FACTORY_SINGLETON_CONSTRUCTOR(nsIdleServiceMorphOS,
                                         nsIdleServiceMorphOS::GetInstance)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsAlertsServiceMorphOS)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsPromptServiceMorphOS)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsNativeMenuServiceMorphOS)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsScreenManagerMorphOS)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsSound)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsClipboard)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsColorPicker)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsDragServiceMorphOS)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsTransferable)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsHTMLFormatConverter)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsClipboardHelper)

#ifdef NS_PRINTING
NS_GENERIC_FACTORY_CONSTRUCTOR(nsDeviceContextSpecMorphOS)
NS_GENERIC_FACTORY_CONSTRUCTOR(nsPrinterEnumeratorMorphOS)
NS_GENERIC_FACTORY_CONSTRUCTOR_INIT(nsPrintOptions, Init)
NS_GENERIC_FACTORY_CONSTRUCTOR_INIT(nsPrintSession, Init)
#endif

static nsresult
nsFilePickerConstructor(nsISupports* aOuter, REFNSIID aIID, void** aResult)
{
  *aResult = nullptr;
  if (aOuter != nullptr) {
    return NS_ERROR_NO_AGGREGATION;
  }

  bool allowPlatformPicker =
    mozilla::Preferences::GetBool("ui.allow_platform_file_picker", true);

  nsCOMPtr<nsIFilePicker> picker;
  if (allowPlatformPicker) {
    picker = new nsFilePicker;
  } else {
    picker = do_CreateInstance(kXULFilePickerCID);
  }

  if (!picker) {
    return NS_ERROR_OUT_OF_MEMORY;
  }

  return picker->QueryInterface(aIID, aResult);
}

NS_DEFINE_NAMED_CID(NS_WINDOW_CID);
NS_DEFINE_NAMED_CID(NS_CHILD_CID);
NS_DEFINE_NAMED_CID(NS_APPSHELL_CID);
NS_DEFINE_NAMED_CID(NS_FILEPICKER_CID);
NS_DEFINE_NAMED_CID(NS_COLORPICKER_CID);
NS_DEFINE_NAMED_CID(NS_SCREENMANAGER_CID);
NS_DEFINE_NAMED_CID(NS_IDLE_SERVICE_CID);
NS_DEFINE_NAMED_CID(NS_SOUND_CID);
NS_DEFINE_NAMED_CID(NS_CLIPBOARD_CID);
NS_DEFINE_NAMED_CID(NS_DRAGSERVICE_CID);
NS_DEFINE_NAMED_CID(NS_TRANSFERABLE_CID);
NS_DEFINE_NAMED_CID(NS_HTMLFORMATCONVERTER_CID);
NS_DEFINE_NAMED_CID(NS_CLIPBOARDHELPER_CID);
NS_DEFINE_NAMED_CID(NS_NATIVEMENUSERVICE_CID);
NS_DEFINE_NAMED_CID(NS_SYSTEMALERTSSERVICE_CID);
#ifdef NS_PRINTING
NS_DEFINE_NAMED_CID(NS_DEVICE_CONTEXT_SPEC_CID);
NS_DEFINE_NAMED_CID(NS_PRINTER_ENUMERATOR_CID);
NS_DEFINE_NAMED_CID(NS_PRINTSETTINGSSERVICE_CID);
NS_DEFINE_NAMED_CID(NS_PRINTSESSION_CID);
#endif

static const mozilla::Module::CIDEntry kWidgetCIDs[] = {
  { &kNS_WINDOW_CID, false, nullptr, nsWindowConstructor },
  { &kNS_CHILD_CID, false, nullptr, nsWindowConstructor },
  { &kNS_APPSHELL_CID, false, nullptr, nsAppShellConstructor },
  { &kNS_FILEPICKER_CID, false, nullptr, nsFilePickerConstructor,
    mozilla::Module::MAIN_PROCESS_ONLY },
  { &kNS_COLORPICKER_CID, false, nullptr, nsColorPickerConstructor,
    mozilla::Module::MAIN_PROCESS_ONLY },
  { &kMorphOSRequesterCID, false, nullptr, nsPromptServiceMorphOSConstructor,
    mozilla::Module::MAIN_PROCESS_ONLY },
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
  { &kNS_NATIVEMENUSERVICE_CID, true, nullptr, nsNativeMenuServiceMorphOSConstructor,
    mozilla::Module::MAIN_PROCESS_ONLY },
  { &kNS_SYSTEMALERTSSERVICE_CID, false, nullptr, nsAlertsServiceMorphOSConstructor,
    mozilla::Module::MAIN_PROCESS_ONLY },
#ifdef NS_PRINTING
  { &kNS_DEVICE_CONTEXT_SPEC_CID, false, nullptr,
    nsDeviceContextSpecMorphOSConstructor },
  { &kNS_PRINTER_ENUMERATOR_CID, false, nullptr,
    nsPrinterEnumeratorMorphOSConstructor },
  { &kNS_PRINTSETTINGSSERVICE_CID, false, nullptr, nsPrintOptionsConstructor },
  { &kNS_PRINTSESSION_CID, false, nullptr, nsPrintSessionConstructor },
#endif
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
  { "@mozilla.org/filepicker;1", &kNS_FILEPICKER_CID,
    mozilla::Module::MAIN_PROCESS_ONLY },
  { "@mozilla.org/colorpicker;1", &kNS_COLORPICKER_CID,
    mozilla::Module::MAIN_PROCESS_ONLY },
  { "@mozilla.org/widget/morphos-requester;1", &kMorphOSRequesterCID,
    mozilla::Module::MAIN_PROCESS_ONLY },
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
  { "@mozilla.org/widget/nativemenuservice;1", &kNS_NATIVEMENUSERVICE_CID,
    mozilla::Module::MAIN_PROCESS_ONLY },
  { NS_SYSTEMALERTSERVICE_CONTRACTID, &kNS_SYSTEMALERTSSERVICE_CID,
    mozilla::Module::MAIN_PROCESS_ONLY },
#ifdef NS_PRINTING
  { "@mozilla.org/gfx/devicecontextspec;1", &kNS_DEVICE_CONTEXT_SPEC_CID },
  { "@mozilla.org/gfx/printerenumerator;1", &kNS_PRINTER_ENUMERATOR_CID },
  { "@mozilla.org/gfx/printsettings-service;1", &kNS_PRINTSETTINGSSERVICE_CID },
  { "@mozilla.org/gfx/printsession;1", &kNS_PRINTSESSION_CID },
#endif
  { nullptr }
};

static void
nsWidgetMorphOSModuleDtor()
{
  nsAlertsServiceMorphOS::Shutdown();
  nsNativeMenuServiceMorphOS::Shutdown();
  nsLookAndFeel::Shutdown();
  nsFilePicker::Shutdown();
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
