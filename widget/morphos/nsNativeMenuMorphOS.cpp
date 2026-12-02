/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsNativeMenuMorphOS.h"

#include "MorphOSMUI.h"
#include "mozilla/AutoRestore.h"
#include "mozilla/MouseEvents.h"
#include "mozilla/Preferences.h"
#include "mozilla/RefPtr.h"
#include "mozilla/dom/Element.h"
#include "nsBindingManager.h"
#include "nsGkAtoms.h"
#include "nsIAtom.h"
#include "nsIContent.h"
#include "nsIDocument.h"
#include "nsIDOMDocument.h"
#include "nsIDOMEvent.h"
#include "nsIDOMEventTarget.h"
#include "nsIDOMXULCommandEvent.h"
#include "nsNativeCharsetUtils.h"
#include "nsReadableUtils.h"
#include "nsString.h"
#include "nsThreadUtils.h"
#include "nsWindow.h"

using namespace mozilla;
using namespace mozilla::dom;
using namespace mozilla::widget;

namespace {

constexpr size_t kMaxLabelChars = 56;
constexpr int kMaxMenuDepth = 6;
constexpr char kShowInWindowMenuBarPref[] = "morphos.menubar.show_in_window";

struct MenuActionEntry
{
  uint32_t returnID = 0;
  nsNativeMenuBarMorphOS* owner = nullptr;
  nsCOMPtr<nsIContent> content;
  bool isCheckbox = false;
  bool isRadio = false;
};

static nsTArray<MenuActionEntry>* sActionMap = nullptr;
static nsTArray<nsNativeMenuBarMorphOS*>* sLiveMenuBars = nullptr;
static bool sPrefCallbackRegistered = false;
static uint32_t sNextDynamicID = MorphOSMUI::kDynamicMenuIdBase;

static void
OnMenuBarPrefChanged(const char* aPref, void* aClosure)
{
  (void)aPref;
  (void)aClosure;
  if (!sLiveMenuBars) {
    return;
  }
  AutoTArray<RefPtr<nsNativeMenuBarMorphOS>, 4> bars;
  for (size_t i = 0; i < sLiveMenuBars->Length(); ++i) {
    nsNativeMenuBarMorphOS* bar = (*sLiveMenuBars)[i];
    if (bar && !bar->IsDestroyed()) {
      bars.AppendElement(bar);
    }
  }
  for (size_t i = 0; i < bars.Length(); ++i) {
    if (!bars[i]->IsDestroyed()) {
      bars[i]->UpdateShellShowingMenuBar();
    }
  }
}

static void
RegisterLiveMenuBar(nsNativeMenuBarMorphOS* aBar)
{
  if (!aBar) {
    return;
  }
  if (!sLiveMenuBars) {
    sLiveMenuBars = new nsTArray<nsNativeMenuBarMorphOS*>();
  }
  if (!sLiveMenuBars->Contains(aBar)) {
    sLiveMenuBars->AppendElement(aBar);
  }
  if (!sPrefCallbackRegistered) {
    if (NS_SUCCEEDED(Preferences::RegisterCallback(OnMenuBarPrefChanged,
                                                   kShowInWindowMenuBarPref))) {
      sPrefCallbackRegistered = true;
    }
  }
}

static void
UnregisterLiveMenuBar(nsNativeMenuBarMorphOS* aBar)
{
  if (!sLiveMenuBars || !aBar) {
    return;
  }
  sLiveMenuBars->RemoveElement(aBar);
}

static nsIAtom*
ShellShowingMenubarAtom()
{
  static nsIAtom* sAtom = NS_Atomize("shellshowingmenubar").take();
  return sAtom;
}

static nsIAtom*
ToolbarIdAtom()
{
  static nsIAtom* sAtom = NS_Atomize("toolbarId").take();
  return sAtom;
}

static nsIAtom*
SimulatedPlacesNodeAtom()
{
  static nsIAtom* sAtom = NS_Atomize("simulated-places-node").take();
  return sAtom;
}

static bool
IsReturnIDInUse(uint32_t aId, const nsTArray<MenuActionEntry>& aStaged)
{
  if (sActionMap) {
    for (size_t i = 0; i < sActionMap->Length(); ++i) {
      if ((*sActionMap)[i].returnID == aId) {
        return true;
      }
    }
  }
  for (size_t i = 0; i < aStaged.Length(); ++i) {
    if (aStaged[i].returnID == aId) {
      return true;
    }
  }
  return false;
}

static uint32_t
StageMenuAction(nsNativeMenuBarMorphOS* aOwner,
                nsIContent* aContent,
                bool aIsCheckbox,
                bool aIsRadio,
                nsTArray<MenuActionEntry>& aStaged)
{
  if (!aOwner || !aContent) {
    return 0;
  }

  for (uint32_t tries = 0; tries < 65536; ++tries) {
    uint32_t id = sNextDynamicID++;
    if (sNextDynamicID > MorphOSMUI::kDynamicMenuIdMax ||
        sNextDynamicID < MorphOSMUI::kDynamicMenuIdBase) {
      sNextDynamicID = MorphOSMUI::kDynamicMenuIdBase;
    }
    if (!IsReturnIDInUse(id, aStaged)) {
      MenuActionEntry entry;
      entry.returnID = id;
      entry.owner = aOwner;
      entry.content = aContent;
      entry.isCheckbox = aIsCheckbox;
      entry.isRadio = aIsRadio;
      aStaged.AppendElement(entry);
      return id;
    }
  }
  return 0;
}

static void
UnregisterOwnerActions(nsNativeMenuBarMorphOS* aOwner)
{
  if (!sActionMap || !aOwner) {
    return;
  }
  for (size_t i = sActionMap->Length(); i > 0; --i) {
    if ((*sActionMap)[i - 1].owner == aOwner) {
      sActionMap->RemoveElementAt(i - 1);
    }
  }
}

static nsIAtom*
ResolveXULTag(nsIContent* aContent)
{
  if (!aContent || !aContent->IsElement()) {
    return nullptr;
  }
  nsIDocument* doc = aContent->OwnerDoc();
  if (doc && doc->BindingManager()) {
    int32_t ns = kNameSpaceID_None;
    nsCOMPtr<nsIAtom> tag = doc->BindingManager()->ResolveTag(aContent, &ns);
    if (tag) {
      return tag;
    }
  }
  return aContent->NodeInfo()->NameAtom();
}

static Element*
ResolveObservedElement(nsIContent* aContent, nsIAtom* aAttr)
{
  if (!aContent) {
    return nullptr;
  }
  nsAutoString refId;
  if (!aContent->GetAttr(kNameSpaceID_None, aAttr, refId) || refId.IsEmpty()) {
    return nullptr;
  }
  nsIDocument* doc = aContent->OwnerDoc();
  return doc ? doc->GetElementById(refId) : nullptr;
}

static bool
GetEffectiveAttr(nsIContent* aContent, nsIAtom* aAttr, nsAString& aOut)
{
  aOut.Truncate();
  if (!aContent) {
    return false;
  }
  if (aContent->GetAttr(kNameSpaceID_None, aAttr, aOut)) {
    return true;
  }
  if (Element* cmd = ResolveObservedElement(aContent, nsGkAtoms::command)) {
    if (cmd->GetAttr(kNameSpaceID_None, aAttr, aOut)) {
      return true;
    }
  }
  if (Element* obs = ResolveObservedElement(aContent, nsGkAtoms::observes)) {
    if (obs->GetAttr(kNameSpaceID_None, aAttr, aOut)) {
      return true;
    }
  }
  return false;
}

static bool
IsAttrTrue(nsIContent* aContent, nsIAtom* aAttr)
{
  nsAutoString val;
  return GetEffectiveAttr(aContent, aAttr, val) && val.EqualsLiteral("true");
}

static bool
IsItemHidden(nsIContent* aContent)
{
  return IsAttrTrue(aContent, nsGkAtoms::hidden) ||
         IsAttrTrue(aContent, nsGkAtoms::collapsed);
}

static bool
IsAlwaysEnabledEditCommand(const nsAString& aCmdId)
{
  return aCmdId.EqualsLiteral("cmd_undo") ||
         aCmdId.EqualsLiteral("cmd_redo") ||
         aCmdId.EqualsLiteral("cmd_cut") ||
         aCmdId.EqualsLiteral("cmd_copy") ||
         aCmdId.EqualsLiteral("cmd_paste") ||
         aCmdId.EqualsLiteral("cmd_delete") ||
         aCmdId.EqualsLiteral("cmd_selectAll");
}

static bool
IsItemDisabled(nsIContent* aContent)
{
  nsAutoString cmdId;
  if (aContent->GetAttr(kNameSpaceID_None, nsGkAtoms::command, cmdId) &&
      IsAlwaysEnabledEditCommand(cmdId)) {
    return false;
  }
  return IsAttrTrue(aContent, nsGkAtoms::disabled);
}

// Convert a UTF-16 XUL label to MorphOS system charset, normalizing common
// Unicode punctuation and stripping ESC/control chars so untrusted titles
// cannot inject MUI text-engine formatting codes.
static void
FormatSystemMenuLabel(const nsAString& aSrc, nsCString& aOut)
{
  aOut.Truncate();
  nsAutoString trimmed;
  const char16_t* p = aSrc.BeginReading();
  const char16_t* end = aSrc.EndReading();
  size_t count = 0;
  bool truncated = false;

  for (; p < end; ++p) {
    char16_t ch = *p;
    if (ch == 0x001B || ch == '\r' || ch == '\n') {
      continue;
    }
    if (count >= kMaxLabelChars) {
      truncated = true;
      break;
    }
    trimmed.Append(ch);
    ++count;
  }
  if (truncated) {
    trimmed.AppendLiteral("...");
  }

  MorphOSMUI::ConvertUTF16ToSystemText(trimmed, aOut);
  aOut.Trim(" \t");
}

static void
FormatKeyCodeName(const nsAString& aKeyCode, nsACString& aOut)
{
  aOut.Truncate();
  if (aKeyCode.EqualsLiteral("VK_DELETE")) {
    aOut.AssignLiteral("Del");
  } else if (aKeyCode.EqualsLiteral("VK_BACK")) {
    aOut.AssignLiteral("Backspace");
  } else if (aKeyCode.EqualsLiteral("VK_ESCAPE")) {
    aOut.AssignLiteral("Esc");
  } else if (aKeyCode.EqualsLiteral("VK_TAB")) {
    aOut.AssignLiteral("Tab");
  } else if (aKeyCode.EqualsLiteral("VK_RETURN")) {
    aOut.AssignLiteral("Return");
  } else if (aKeyCode.EqualsLiteral("VK_LEFT")) {
    aOut.AssignLiteral("Left");
  } else if (aKeyCode.EqualsLiteral("VK_RIGHT")) {
    aOut.AssignLiteral("Right");
  } else if (aKeyCode.EqualsLiteral("VK_UP")) {
    aOut.AssignLiteral("Up");
  } else if (aKeyCode.EqualsLiteral("VK_DOWN")) {
    aOut.AssignLiteral("Down");
  } else if (aKeyCode.EqualsLiteral("VK_HOME")) {
    aOut.AssignLiteral("Home");
  } else if (aKeyCode.EqualsLiteral("VK_END")) {
    aOut.AssignLiteral("End");
  } else if (aKeyCode.EqualsLiteral("VK_PAGE_UP")) {
    aOut.AssignLiteral("PgUp");
  } else if (aKeyCode.EqualsLiteral("VK_PAGE_DOWN")) {
    aOut.AssignLiteral("PgDn");
  } else if (StringBeginsWith(aKeyCode, NS_LITERAL_STRING("VK_F")) &&
             aKeyCode.Length() >= 5 && aKeyCode.Length() <= 6) {
    // VK_F1..VK_F12 -> F1..F12
    LossyCopyUTF16toASCII(Substring(aKeyCode, 3), aOut);
  }
}

static void
FormatShortcutFromKeyElement(nsIContent* aMenuItem,
                             bool aItemEnabled,
                             bool aUsedNativeShortcuts[128],
                             nsACString& aOut,
                             bool* aOutCommandString)
{
  aOut.Truncate();
  *aOutCommandString = true;

  Element* keyEl = ResolveObservedElement(aMenuItem, nsGkAtoms::key);
  if (!keyEl) {
    return;
  }

  nsAutoCString keyPart;
  char nativeKey = 0;
  nsAutoString keyVal;
  if (keyEl->GetAttr(kNameSpaceID_None, nsGkAtoms::key, keyVal) &&
      !keyVal.IsEmpty()) {
    char16_t ch = keyVal[0];
    if (ch >= 'a' && ch <= 'z') {
      ch = static_cast<char16_t>(ch - 'a' + 'A');
    }
    if (ch > 0x20 && ch < 0x7F) {
      keyPart.Append(static_cast<char>(ch));
      if (keyVal.Length() == 1) {
        nativeKey = static_cast<char>(ch);
      }
    }
  } else if (keyEl->GetAttr(kNameSpaceID_None, nsGkAtoms::keycode, keyVal) &&
             !keyVal.IsEmpty()) {
    FormatKeyCodeName(keyVal, keyPart);
  }

  if (keyPart.IsEmpty()) {
    return;
  }

  bool hasShift = false;
  bool hasCtrl = false;
  bool hasAlt = false;
  bool hasAccel = false;
  bool hasMeta = false;
  bool hasOther = false;

  nsAutoString mods;
  if (keyEl->GetAttr(kNameSpaceID_None, nsGkAtoms::modifiers, mods) &&
      !mods.IsEmpty()) {
    nsAutoCString modsAscii;
    LossyCopyUTF16toASCII(mods, modsAscii);
    const char* p = modsAscii.get();
    while (*p) {
      while (*p == ' ' || *p == '\t' || *p == ',') {
        ++p;
      }
      if (!*p) {
        break;
      }
      const char* start = p;
      while (*p && *p != ' ' && *p != '\t' && *p != ',') {
        ++p;
      }
      nsDependentCSubstring tok(start, p - start);
      if (tok.LowerCaseEqualsLiteral("shift")) {
        hasShift = true;
      } else if (tok.LowerCaseEqualsLiteral("control")) {
        hasCtrl = true;
      } else if (tok.LowerCaseEqualsLiteral("alt")) {
        hasAlt = true;
      } else if (tok.LowerCaseEqualsLiteral("accel")) {
        hasAccel = true;
      } else if (tok.LowerCaseEqualsLiteral("meta")) {
        hasMeta = true;
      } else {
        hasOther = true;
      }
    }
  }

  // Emit native Intuition single-char shortcuts (Command/Amiga key icon) for
  // unique, enabled accel+<char> leaves; keep commandString=true display text
  // for disabled items, multi-modifier chords, function keys, and duplicates.
  if (aItemEnabled && nativeKey != 0 &&
      hasAccel && !hasShift && !hasCtrl && !hasAlt && !hasMeta && !hasOther &&
      aUsedNativeShortcuts &&
      !aUsedNativeShortcuts[static_cast<unsigned char>(nativeKey)]) {
    aUsedNativeShortcuts[static_cast<unsigned char>(nativeKey)] = true;
    aOut.Append(nativeKey);
    *aOutCommandString = false;
    return;
  }

  if (hasCtrl) {
    aOut.AppendLiteral("Ctrl+");
  }
  if (hasAlt) {
    aOut.AppendLiteral("Alt+");
  }
  if (hasShift) {
    aOut.AppendLiteral("Shift+");
  }
  if (hasAccel || hasMeta) {
    aOut.AppendLiteral("Amiga+");
  }
  aOut.Append(keyPart);
}

static nsIContent*
FindMenuPopupChild(nsIContent* aMenu)
{
  if (!aMenu) {
    return nullptr;
  }
  const uint32_t count = aMenu->GetChildCount();
  for (uint32_t i = 0; i < count; ++i) {
    nsIContent* child = aMenu->GetChildAt(i);
    if (ResolveXULTag(child) == nsGkAtoms::menupopup) {
      return child;
    }
  }
  return nullptr;
}

static void
SanitizeSeparators(nsTArray<MorphOSMUIMenuItem>& aItems)
{
  // Drop leading separators and collapse consecutive duplicates.
  bool prevSep = true;
  for (size_t i = 0; i < aItems.Length();) {
    if (aItems[i].kind == MorphOSMUIMenuItem::Kind::Separator) {
      if (prevSep) {
        aItems.RemoveElementAt(i);
        continue;
      }
      prevSep = true;
    } else {
      prevSep = false;
    }
    ++i;
  }
  // Drop trailing separator.
  while (!aItems.IsEmpty() &&
         aItems.LastElement().kind == MorphOSMUIMenuItem::Kind::Separator) {
    aItems.RemoveElementAt(aItems.Length() - 1);
  }
}

static bool
HasEnabledMenuItem(const nsTArray<MorphOSMUIMenuItem>& aItems)
{
  for (size_t i = 0; i < aItems.Length(); ++i) {
    if (aItems[i].kind != MorphOSMUIMenuItem::Kind::Separator &&
        aItems[i].enabled) {
      return true;
    }
  }
  return false;
}

static void
BuildMenuItemsFromPopup(nsNativeMenuBarMorphOS* aOwner,
                        nsIContent* aPopup,
                        int aDepth,
                        nsTArray<MorphOSMUIMenuItem>& aOut,
                        nsTArray<MenuActionEntry>& aStagedActions,
                        bool aUsedNativeShortcuts[128],
                        uint32_t* aAboutReturnID,
                        uint32_t* aPreferencesReturnID)
{
  if (!aPopup || aDepth > kMaxMenuDepth) {
    return;
  }

  const uint32_t count = aPopup->GetChildCount();
  for (uint32_t i = 0; i < count; ++i) {
    nsIContent* child = aPopup->GetChildAt(i);
    if (!child || !child->IsElement() || IsItemHidden(child)) {
      continue;
    }

    nsIAtom* tag = ResolveXULTag(child);
    if (tag == nsGkAtoms::menuseparator) {
      MorphOSMUIMenuItem sep;
      sep.kind = MorphOSMUIMenuItem::Kind::Separator;
      aOut.AppendElement(sep);
      continue;
    }

    nsAutoString itemId;
    child->GetAttr(kNameSpaceID_None, nsGkAtoms::id, itemId);

    if (tag == nsGkAtoms::menuitem) {
      // Already represented in the native MorphOS BlueFox menu.
      if (itemId.EqualsLiteral("menu_FileQuitItem")) {
        continue;
      }
      // Route XUL About BlueFox into the native MorphOS BlueFox menu so it
      // opens BlueFox's branded aboutDialog.xul inside a MUI dialog window.
      if (itemId.EqualsLiteral("aboutName")) {
        if (aAboutReturnID && *aAboutReturnID == 0) {
          *aAboutReturnID =
            StageMenuAction(aOwner, child, false, false, aStagedActions);
        }
        continue;
      }
      // Hide the dead "Menu Bar" toolbar toggle while native screenbar menus
      // replace the in-window XUL menubar.
      nsAutoString tbId;
      if (child->GetAttr(kNameSpaceID_None, ToolbarIdAtom(), tbId) &&
          tbId.EqualsLiteral("toolbar-menubar")) {
        continue;
      }
      // Route XUL Preferences into the native MorphOS Settings menu instead of
      // duplicating it under Tools.
      if (itemId.EqualsLiteral("menu_preferences")) {
        if (aPreferencesReturnID && *aPreferencesReturnID == 0) {
          *aPreferencesReturnID =
            StageMenuAction(aOwner, child, false, false, aStagedActions);
        }
        continue;
      }
      if ((itemId.EqualsLiteral("subscribeToPageMenuitem") ||
           itemId.EqualsLiteral("menu_bookmarkAllTabs")) &&
          IsItemDisabled(child)) {
        continue;
      }
      // Group simulated recent-bookmark siblings under an enabled submenu
      // instead of leaving a permanently disabled section header at top level.
      if (itemId.EqualsLiteral("menu_recentBookmarks")) {
        nsAutoString headerRawLabel;
        GetEffectiveAttr(child, nsGkAtoms::label, headerRawLabel);
        nsAutoCString headerSysLabel;
        FormatSystemMenuLabel(headerRawLabel, headerSysLabel);

        MorphOSMUIMenuItem recentSub;
        recentSub.kind = MorphOSMUIMenuItem::Kind::Submenu;
        recentSub.label = headerSysLabel;
        recentSub.enabled = true;

        while (i + 1 < count) {
          nsIContent* next = aPopup->GetChildAt(i + 1);
          if (!next || !next->IsElement() ||
              ResolveXULTag(next) != nsGkAtoms::menuitem ||
              !next->HasAttr(kNameSpaceID_None, SimulatedPlacesNodeAtom())) {
            break;
          }
          ++i;
          if (IsItemHidden(next)) {
            continue;
          }
          nsAutoString simRawLabel;
          GetEffectiveAttr(next, nsGkAtoms::label, simRawLabel);
          nsAutoCString simSysLabel;
          FormatSystemMenuLabel(simRawLabel, simSysLabel);
          if (simSysLabel.IsEmpty()) {
            continue;
          }
          MorphOSMUIMenuItem simItem;
          simItem.kind = MorphOSMUIMenuItem::Kind::Item;
          simItem.label = simSysLabel;
          simItem.enabled = !IsItemDisabled(next);
          FormatShortcutFromKeyElement(next, simItem.enabled,
                                       aUsedNativeShortcuts,
                                       simItem.shortcut,
                                       &simItem.commandString);
          simItem.returnID =
            StageMenuAction(aOwner, next, false, false, aStagedActions);
          recentSub.children.AppendElement(simItem);
        }

        if (!headerSysLabel.IsEmpty() && !recentSub.children.IsEmpty()) {
          aOut.AppendElement(Move(recentSub));
        }
        continue;
      }

      nsAutoString rawLabel;
      GetEffectiveAttr(child, nsGkAtoms::label, rawLabel);
      nsAutoCString sysLabel;
      FormatSystemMenuLabel(rawLabel, sysLabel);
      if (sysLabel.IsEmpty()) {
        continue;
      }

      nsAutoString typeAttr;
      GetEffectiveAttr(child, nsGkAtoms::type, typeAttr);
      const bool isCheckbox = typeAttr.EqualsLiteral("checkbox");
      const bool isRadio = typeAttr.EqualsLiteral("radio");

      MorphOSMUIMenuItem item;
      item.kind = MorphOSMUIMenuItem::Kind::Item;
      item.label = sysLabel;
      item.enabled = !IsItemDisabled(child);
      FormatShortcutFromKeyElement(child, item.enabled, aUsedNativeShortcuts,
                                   item.shortcut, &item.commandString);
      item.checkit = isCheckbox || isRadio;
      item.toggle = isCheckbox;
      item.checked = item.checkit && IsAttrTrue(child, nsGkAtoms::checked);
      item.returnID =
        StageMenuAction(aOwner, child, isCheckbox, isRadio, aStagedActions);
      aOut.AppendElement(item);
      continue;
    }

    if (tag == nsGkAtoms::menu && aDepth < kMaxMenuDepth) {
      nsAutoString rawLabel;
      GetEffectiveAttr(child, nsGkAtoms::label, rawLabel);
      nsAutoCString sysLabel;
      FormatSystemMenuLabel(rawLabel, sysLabel);
      if (sysLabel.IsEmpty()) {
        continue;
      }

      MorphOSMUIMenuItem sub;
      sub.kind = MorphOSMUIMenuItem::Kind::Submenu;
      sub.label = sysLabel;
      sub.enabled = !IsItemDisabled(child);
      if (nsIContent* subPopup = FindMenuPopupChild(child)) {
        BuildMenuItemsFromPopup(aOwner, subPopup, aDepth + 1, sub.children,
                                aStagedActions, aUsedNativeShortcuts,
                                aAboutReturnID, aPreferencesReturnID);
        SanitizeSeparators(sub.children);
      }
      if ((itemId.EqualsLiteral("bookmarksToolbarFolderMenu") ||
           itemId.EqualsLiteral("menu_unsortedBookmarks")) &&
          !HasEnabledMenuItem(sub.children)) {
        continue;
      }
      if (sub.children.IsEmpty()) {
        sub.kind = MorphOSMUIMenuItem::Kind::Item;
        sub.enabled = false;
      }
      aOut.AppendElement(sub);
    }
  }
}

static void
HandleDynamicMenuAction(uint32_t aReturnID)
{
  if (!sActionMap) {
    return;
  }

  RefPtr<nsNativeMenuBarMorphOS> bar;
  nsCOMPtr<nsIContent> targetContent;
  bool isCheckbox = false;
  bool isRadio = false;

  for (size_t i = 0; i < sActionMap->Length(); ++i) {
    if ((*sActionMap)[i].returnID == aReturnID) {
      bar = (*sActionMap)[i].owner;
      targetContent = (*sActionMap)[i].content;
      isCheckbox = (*sActionMap)[i].isCheckbox;
      isRadio = (*sActionMap)[i].isRadio;
      break;
    }
  }

  if (!bar || bar->IsDestroyed() || !targetContent) {
    return;
  }

  if (!targetContent->AttrValueIs(kNameSpaceID_None, nsGkAtoms::autocheck,
                                  nsGkAtoms::_false, eCaseMatters)) {
    const bool currentlyChecked = IsAttrTrue(targetContent, nsGkAtoms::checked);
    if (isCheckbox) {
      targetContent->SetAttr(kNameSpaceID_None, nsGkAtoms::checked,
                             currentlyChecked ? NS_LITERAL_STRING("false")
                                              : NS_LITERAL_STRING("true"),
                             true);
    } else if (isRadio && !currentlyChecked) {
      nsAutoString groupName;
      if (targetContent->GetAttr(kNameSpaceID_None, nsGkAtoms::name, groupName) &&
          !groupName.IsEmpty()) {
        if (nsIContent* parent = targetContent->GetParent()) {
          nsTArray<nsCOMPtr<nsIContent>> toUncheck;
          for (nsIContent* sib = parent->GetFirstChild(); sib;
               sib = sib->GetNextSibling()) {
            if (sib == targetContent || !sib->IsElement() ||
                ResolveXULTag(sib) != nsGkAtoms::menuitem) {
              continue;
            }
            nsAutoString sibType;
            nsAutoString sibName;
            if (GetEffectiveAttr(sib, nsGkAtoms::type, sibType) &&
                sibType.EqualsLiteral("radio") &&
                sib->GetAttr(kNameSpaceID_None, nsGkAtoms::name, sibName) &&
                sibName.Equals(groupName)) {
              toUncheck.AppendElement(sib);
            }
          }
          for (size_t i = 0; i < toUncheck.Length(); ++i) {
            toUncheck[i]->UnsetAttr(kNameSpaceID_None, nsGkAtoms::checked, true);
          }
        }
      }
      targetContent->SetAttr(kNameSpaceID_None, nsGkAtoms::checked,
                             NS_LITERAL_STRING("true"), true);
    }
  }

  nsIDocument* doc = targetContent->OwnerDoc();
  nsCOMPtr<nsIDOMEventTarget> target = do_QueryInterface(targetContent);
  nsCOMPtr<nsIDOMDocument> domDoc = do_QueryInterface(doc);
  if (domDoc && target) {
    nsCOMPtr<nsIDOMEvent> event;
    domDoc->CreateEvent(NS_LITERAL_STRING("xulcommandevent"),
                        getter_AddRefs(event));
    nsCOMPtr<nsIDOMXULCommandEvent> command = do_QueryInterface(event);
    if (command) {
      command->InitCommandEvent(NS_LITERAL_STRING("command"),
                                true, true, doc->GetInnerWindow(), 0,
                                false, false, false, false, nullptr);
      event->SetTrusted(true);
      bool dummy = false;
      target->DispatchEvent(event, &dummy);
    }
  }
}

static void
DispatchPopupEvent(nsIContent* aPopup, EventMessage aMessage)
{
  if (!aPopup) {
    return;
  }
  WidgetMouseEvent event(true, aMessage, nullptr, WidgetMouseEvent::eReal);
  aPopup->DispatchDOMEvent(&event, nullptr, nullptr, nullptr);
}

// PlacesMenu populates folder <menupopup> elements lazily on popupshowing and
// inserts hidden marker nodes once built, so unpopulated folders have zero
// DOM children while already-populated folders require no repeat JS dispatch.
static void
PopulateBookmarkPopupTree(nsNativeMenuBarMorphOS* aBar,
                          nsIContent* aPopup,
                          int aDepth)
{
  if (!aBar || aBar->IsDestroyed() || !aPopup || aDepth >= kMaxMenuDepth) {
    return;
  }

  nsTArray<nsCOMPtr<nsIContent>> subPopups;
  const uint32_t count = aPopup->GetChildCount();
  for (uint32_t i = 0; i < count; ++i) {
    nsIContent* child = aPopup->GetChildAt(i);
    if (!child || !child->IsElement() || IsItemHidden(child) ||
        ResolveXULTag(child) != nsGkAtoms::menu) {
      continue;
    }
    if (nsIContent* subPopup = FindMenuPopupChild(child)) {
      subPopups.AppendElement(subPopup);
    }
  }

  for (size_t i = 0; i < subPopups.Length() && !aBar->IsDestroyed(); ++i) {
    nsIContent* subPopup = subPopups[i];
    if (!subPopup->IsInComposedDoc()) {
      continue;
    }
    if (subPopup->GetChildCount() == 0) {
      DispatchPopupEvent(subPopup, eXULPopupShowing);
      if (aBar->IsDestroyed()) {
        return;
      }
      if (!subPopup->IsInComposedDoc()) {
        continue;
      }
      DispatchPopupEvent(subPopup, eXULPopupHidden);
      if (aBar->IsDestroyed()) {
        return;
      }
      if (!subPopup->IsInComposedDoc()) {
        continue;
      }
    }
    PopulateBookmarkPopupTree(aBar, subPopup, aDepth + 1);
  }
}

static bool
ShouldLazyPopulateMenu(const nsAString& aMenuId)
{
  return aMenuId.EqualsLiteral("history-menu") ||
         aMenuId.EqualsLiteral("bookmarksMenu") ||
         aMenuId.EqualsLiteral("view-menu") ||
         aMenuId.EqualsLiteral("tools-menu");
}

class RebuildMenuRunnable final : public Runnable
{
public:
  explicit RebuildMenuRunnable(nsNativeMenuBarMorphOS* aBar)
    : mBar(aBar)
  {}

  NS_IMETHOD Run() override
  {
    if (mBar && !mBar->IsDestroyed()) {
      mBar->RebuildNow();
    }
    return NS_OK;
  }

private:
  RefPtr<nsNativeMenuBarMorphOS> mBar;
};

class LazyPopulateRunnable final : public Runnable
{
public:
  explicit LazyPopulateRunnable(nsNativeMenuBarMorphOS* aBar)
    : mBar(aBar)
  {}

  NS_IMETHOD Run() override
  {
    if (mBar && !mBar->IsDestroyed()) {
      mBar->RunLazyPopulate();
    }
    return NS_OK;
  }

private:
  RefPtr<nsNativeMenuBarMorphOS> mBar;
};

} // namespace

NS_IMPL_ISUPPORTS(nsNativeMenuBarMorphOS, nsIMutationObserver)

nsNativeMenuBarMorphOS::nsNativeMenuBarMorphOS(nsWindow* aWindow,
                                               nsIContent* aMenuBarNode)
  : mWindow(aWindow)
  , mMenuBarNode(aMenuBarNode)
  , mDestroyed(false)
  , mRebuildScheduled(false)
  , mInRebuild(false)
  , mInLazyPopulate(false)
  , mLazyPopulateDone(false)
{
}

nsNativeMenuBarMorphOS::~nsNativeMenuBarMorphOS()
{
  Destroy();
}

void
nsNativeMenuBarMorphOS::UpdateShellShowingMenuBar()
{
  if (mDestroyed || !mMenuBarNode) {
    return;
  }
  nsIDocument* doc = mMenuBarNode->OwnerDoc();
  if (!doc) {
    return;
  }
  Element* root = doc->GetRootElement();
  if (!root) {
    return;
  }
  const bool showInWindow =
    Preferences::GetBool(kShowInWindowMenuBarPref, false);
  if (showInWindow) {
    root->UnsetAttr(kNameSpaceID_None, ShellShowingMenubarAtom(), true);
  } else {
    root->SetAttr(kNameSpaceID_None, ShellShowingMenubarAtom(),
                  NS_LITERAL_STRING("true"), true);
  }
}

nsresult
nsNativeMenuBarMorphOS::Init()
{
  if (mDestroyed || !mWindow || !mWindow->GetMUIWindow() || !mMenuBarNode) {
    return NS_ERROR_FAILURE;
  }

  MorphOSMUI::SetMenuActionHandler(&HandleDynamicMenuAction);
  RegisterLiveMenuBar(this);

  auto observeNode = [this](nsIContent* aNode) {
    if (!aNode) {
      return;
    }
    for (nsINode* cur = aNode; cur; cur = cur->GetParentNode()) {
      for (size_t i = 0; i < mObservedNodes.Length(); ++i) {
        if (mObservedNodes[i] == cur) {
          return;
        }
      }
    }
    aNode->AddMutationObserver(this);
    mObservedNodes.AppendElement(aNode);
  };

  observeNode(mMenuBarNode);
  if (nsIDocument* doc = mMenuBarNode->OwnerDoc()) {
    observeNode(doc->GetElementById(NS_LITERAL_STRING("mainCommandSet")));
    observeNode(doc->GetElementById(NS_LITERAL_STRING("mainBroadcasterSet")));
    observeNode(doc->GetElementById(NS_LITERAL_STRING("editMenuCommands")));
  }

  UpdateShellShowingMenuBar();
  RebuildNow();

  RefPtr<Runnable> populate = new LazyPopulateRunnable(this);
  NS_DispatchToCurrentThread(populate);
  return NS_OK;
}

void
nsNativeMenuBarMorphOS::RemoveObservers()
{
  for (size_t i = 0; i < mObservedNodes.Length(); ++i) {
    if (mObservedNodes[i]) {
      mObservedNodes[i]->RemoveMutationObserver(this);
    }
  }
  mObservedNodes.Clear();
}

void
nsNativeMenuBarMorphOS::Destroy()
{
  if (mDestroyed) {
    return;
  }
  mDestroyed = true;
  mRebuildScheduled = false;
  UnregisterLiveMenuBar(this);
  RemoveObservers();
  UnregisterOwnerActions(this);
  mWindow = nullptr;
  mMenuBarNode = nullptr;
}

void
nsNativeMenuBarMorphOS::DetachForExit()
{
  // Called from atexit() when XPCOM/DOM may already be torn down: clear
  // static action entries without invoking DOM/XPCOM releases.
  mDestroyed = true;
  mRebuildScheduled = false;
  mWindow = nullptr;
  UnregisterLiveMenuBar(this);
  if (sActionMap) {
    for (size_t i = 0; i < sActionMap->Length(); ++i) {
      if ((*sActionMap)[i].owner == this) {
        (*sActionMap)[i].owner = nullptr;
      }
    }
  }
}

void
nsNativeMenuBarMorphOS::ScheduleRebuild()
{
  if (mDestroyed || mRebuildScheduled || mInRebuild || mInLazyPopulate) {
    return;
  }
  mRebuildScheduled = true;
  RefPtr<Runnable> runnable = new RebuildMenuRunnable(this);
  if (NS_FAILED(NS_DispatchToCurrentThread(runnable))) {
    mRebuildScheduled = false;
  }
}

void
nsNativeMenuBarMorphOS::RebuildNow()
{
  mRebuildScheduled = false;
  if (mDestroyed || mInRebuild || !mWindow || !mWindow->GetMUIWindow() ||
      !mMenuBarNode || !MorphOSMUI::IsActive()) {
    return;
  }

  RefPtr<nsNativeMenuBarMorphOS> kungFuDeathGrip(this);
  AutoRestore<bool> rebuildGuard(mInRebuild);
  mInRebuild = true;

  if (mLazyPopulateDone) {
    nsCOMPtr<nsIContent> bookmarksPopup;
    const uint32_t barCount = mMenuBarNode->GetChildCount();
    for (uint32_t i = 0; i < barCount; ++i) {
      nsIContent* child = mMenuBarNode->GetChildAt(i);
      if (!child || !child->IsElement() || IsItemHidden(child) ||
          ResolveXULTag(child) != nsGkAtoms::menu) {
        continue;
      }
      nsAutoString menuId;
      child->GetAttr(kNameSpaceID_None, nsGkAtoms::id, menuId);
      if (menuId.EqualsLiteral("bookmarksMenu")) {
        bookmarksPopup = FindMenuPopupChild(child);
        break;
      }
    }
    if (bookmarksPopup) {
      AutoRestore<bool> lazyGuard(mInLazyPopulate);
      mInLazyPopulate = true;
      PopulateBookmarkPopupTree(this, bookmarksPopup, 1);
    }
    if (mDestroyed || !mWindow || !mWindow->GetMUIWindow() ||
        !mMenuBarNode || !MorphOSMUI::IsActive()) {
      return;
    }
  }

  nsTArray<MenuActionEntry> stagedActions;
  nsTArray<MorphOSMUITopMenu> middleMenus;
  MorphOSMUITopMenu helpMenu;
  bool hasHelpMenu = false;
  uint32_t aboutReturnID = 0;
  uint32_t preferencesReturnID = 0;

  // Reserve single-char native Intuition shortcuts owned by BlueFox/Settings.
  bool usedNativeShortcuts[128] = {};
  usedNativeShortcuts[static_cast<unsigned char>('?')] = true;
  usedNativeShortcuts[static_cast<unsigned char>('Q')] = true;
  usedNativeShortcuts[static_cast<unsigned char>(',')] = true;

  const uint32_t count = mMenuBarNode->GetChildCount();
  for (uint32_t i = 0; i < count; ++i) {
    nsIContent* child = mMenuBarNode->GetChildAt(i);
    if (!child || !child->IsElement() ||
        ResolveXULTag(child) != nsGkAtoms::menu ||
        IsItemHidden(child)) {
      continue;
    }

    nsAutoString rawTitle;
    GetEffectiveAttr(child, nsGkAtoms::label, rawTitle);
    nsAutoCString sysTitle;
    FormatSystemMenuLabel(rawTitle, sysTitle);
    if (sysTitle.IsEmpty()) {
      continue;
    }

    MorphOSMUITopMenu top;
    top.title = sysTitle;
    top.enabled = !IsItemDisabled(child);
    if (nsIContent* popup = FindMenuPopupChild(child)) {
      BuildMenuItemsFromPopup(this, popup, 1, top.items, stagedActions,
                              usedNativeShortcuts, &aboutReturnID,
                              &preferencesReturnID);
      SanitizeSeparators(top.items);
    }

    nsAutoString menuId;
    child->GetAttr(kNameSpaceID_None, nsGkAtoms::id, menuId);
    if (menuId.EqualsLiteral("helpMenu")) {
      helpMenu = Move(top);
      hasHelpMenu = true;
    } else {
      middleMenus.AppendElement(Move(top));
    }
  }

  const bool applied = MorphOSMUI::SetWindowMenus(
    mWindow->GetMUIWindow(), middleMenus,
    hasHelpMenu ? &helpMenu : nullptr,
    aboutReturnID, preferencesReturnID);
  if (applied) {
    UnregisterOwnerActions(this);
    if (!stagedActions.IsEmpty()) {
      if (!sActionMap) {
        sActionMap = new nsTArray<MenuActionEntry>();
      }
      sActionMap->AppendElements(Move(stagedActions));
    }
  }
}

void
nsNativeMenuBarMorphOS::RunLazyPopulate()
{
  if (mDestroyed || mLazyPopulateDone || !mMenuBarNode) {
    return;
  }
  mLazyPopulateDone = true;

  RefPtr<nsNativeMenuBarMorphOS> kungFuDeathGrip(this);
  {
    AutoRestore<bool> lazyGuard(mInLazyPopulate);
    mInLazyPopulate = true;

    nsTArray<nsCOMPtr<nsIContent>> popups;
    nsCOMPtr<nsIContent> bookmarksPopup;

    const uint32_t count = mMenuBarNode->GetChildCount();
    for (uint32_t i = 0; i < count; ++i) {
      nsIContent* child = mMenuBarNode->GetChildAt(i);
      if (!child || !child->IsElement() ||
          ResolveXULTag(child) != nsGkAtoms::menu) {
        continue;
      }
      nsAutoString menuId;
      child->GetAttr(kNameSpaceID_None, nsGkAtoms::id, menuId);
      if (!ShouldLazyPopulateMenu(menuId)) {
        continue;
      }
      if (nsIContent* popup = FindMenuPopupChild(child)) {
        popups.AppendElement(popup);
        if (menuId.EqualsLiteral("bookmarksMenu")) {
          bookmarksPopup = popup;
        }
        // Also populate View -> Toolbars submenu so toolbar checkboxes appear.
        if (menuId.EqualsLiteral("view-menu")) {
          const uint32_t subCount = popup->GetChildCount();
          for (uint32_t j = 0; j < subCount; ++j) {
            nsIContent* sub = popup->GetChildAt(j);
            if (!sub || !sub->IsElement()) {
              continue;
            }
            nsAutoString subId;
            sub->GetAttr(kNameSpaceID_None, nsGkAtoms::id, subId);
            if (subId.EqualsLiteral("viewToolbarsMenu")) {
              if (nsIContent* tbPopup = FindMenuPopupChild(sub)) {
                popups.AppendElement(tbPopup);
              }
            }
          }
        }
      }
    }

    for (size_t i = 0; i < popups.Length() && !mDestroyed; ++i) {
      DispatchPopupEvent(popups[i], eXULPopupShowing);
      if (mDestroyed) {
        break;
      }
      DispatchPopupEvent(popups[i], eXULPopupHidden);
    }

    if (!mDestroyed && bookmarksPopup) {
      PopulateBookmarkPopupTree(this, bookmarksPopup, 1);
    }
  }

  if (!mDestroyed) {
    ScheduleRebuild();
  }
}

void
nsNativeMenuBarMorphOS::AttributeChanged(nsIDocument* aDocument,
                                         Element* aElement,
                                         int32_t aNameSpaceID,
                                         nsIAtom* aAttribute,
                                         int32_t aModType,
                                         const nsAttrValue* aOldValue)
{
  if (mDestroyed || mInRebuild || mInLazyPopulate) {
    return;
  }
  if (aAttribute == nsGkAtoms::disabled && aElement) {
    nsAutoString attrId;
    if ((aElement->GetAttr(kNameSpaceID_None, nsGkAtoms::id, attrId) &&
         IsAlwaysEnabledEditCommand(attrId)) ||
        (aElement->GetAttr(kNameSpaceID_None, nsGkAtoms::command, attrId) &&
         IsAlwaysEnabledEditCommand(attrId))) {
      return;
    }
  }
  if (aAttribute == nsGkAtoms::label ||
      aAttribute == nsGkAtoms::disabled ||
      aAttribute == nsGkAtoms::hidden ||
      aAttribute == nsGkAtoms::collapsed ||
      aAttribute == nsGkAtoms::checked ||
      aAttribute == nsGkAtoms::type ||
      aAttribute == nsGkAtoms::key ||
      aAttribute == nsGkAtoms::command ||
      aAttribute == nsGkAtoms::observes) {
    ScheduleRebuild();
  }
}

void
nsNativeMenuBarMorphOS::ContentAppended(nsIDocument* aDocument,
                                        nsIContent* aContainer,
                                        nsIContent* aFirstNewContent,
                                        int32_t aNewIndexInContainer)
{
  if (mDestroyed || mInRebuild || mInLazyPopulate) {
    return;
  }
  ScheduleRebuild();
}

void
nsNativeMenuBarMorphOS::ContentInserted(nsIDocument* aDocument,
                                        nsIContent* aContainer,
                                        nsIContent* aChild,
                                        int32_t aIndexInContainer)
{
  if (mDestroyed || mInRebuild || mInLazyPopulate) {
    return;
  }
  ScheduleRebuild();
}

void
nsNativeMenuBarMorphOS::ContentRemoved(nsIDocument* aDocument,
                                       nsIContent* aContainer,
                                       nsIContent* aChild,
                                       int32_t aIndexInContainer,
                                       nsIContent* aPreviousSibling)
{
  if (mDestroyed || mInRebuild || mInLazyPopulate) {
    return;
  }
  ScheduleRebuild();
}

void
nsNativeMenuBarMorphOS::NodeWillBeDestroyed(const nsINode* aNode)
{
  if (aNode == mMenuBarNode) {
    Destroy();
    return;
  }
  for (size_t i = mObservedNodes.Length(); i > 0; --i) {
    if (mObservedNodes[i - 1] == aNode) {
      mObservedNodes.RemoveElementAt(i - 1);
    }
  }
}

NS_IMPL_ISUPPORTS(nsNativeMenuServiceMorphOS, nsINativeMenuService)

NS_IMETHODIMP
nsNativeMenuServiceMorphOS::CreateNativeMenuBar(nsIWidget* aParent,
                                                nsIContent* aMenuBarNode)
{
  if (!MorphOSMUI::IsActive() || !aParent || !aMenuBarNode) {
    return NS_OK;
  }

  nsWindow* win = nsWindow::FindWindowByWidget(aParent);
  if (!win || !win->GetMUIWindow()) {
    return NS_OK;
  }

  if (nsNativeMenuBarMorphOS* existing = win->GetNativeMenuBar()) {
    if (!existing->IsDestroyed() && existing->GetMenuBarNode() == aMenuBarNode) {
      existing->UpdateShellShowingMenuBar();
      existing->ScheduleRebuild();
      return NS_OK;
    }
  }

  RefPtr<nsNativeMenuBarMorphOS> bar =
    new nsNativeMenuBarMorphOS(win, aMenuBarNode);
  if (NS_SUCCEEDED(bar->Init())) {
    win->SetNativeMenuBar(bar);
  }
  return NS_OK;
}

/* static */ void
nsNativeMenuServiceMorphOS::Shutdown()
{
  if (sPrefCallbackRegistered) {
    Preferences::UnregisterCallback(OnMenuBarPrefChanged,
                                    kShowInWindowMenuBarPref);
    sPrefCallbackRegistered = false;
  }
  MorphOSMUI::SetMenuActionHandler(nullptr);
  delete sLiveMenuBars;
  sLiveMenuBars = nullptr;
  delete sActionMap;
  sActionMap = nullptr;
}
