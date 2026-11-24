/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsClipboard.h"

#include "nsArrayUtils.h"
#include "nsIClipboardOwner.h"
#include "nsISupportsPrimitives.h"
#include "nsPrimitiveHelpers.h"
#include "nsReadableUtils.h"
#include "nsString.h"

#include <libraries/charsets.h>
#include <libraries/clipboard.h>
#include <proto/exec.h>

// Avoid libauto's global library base; every operation owns its open/close.
#define CLIPBOARD_BASE_NAME clipboardBase
#include <ppcinline/clipboard.h>

#include <string.h>

NS_IMPL_ISUPPORTS_INHERITED0(nsClipboard, nsBaseClipboard)

class AutoClipboardLibrary
{
public:
  AutoClipboardLibrary() : mBase(OpenLibrary("clipboard.library", 52)) {}
  ~AutoClipboardLibrary() { if (mBase) CloseLibrary(mBase); }
  struct Library* get() const { return mBase; }

private:
  struct Library* mBase;
};

// clipboard.library accepts zero-terminated strings, not counted binary data.
static bool
ValidText(const nsCString& aText)
{
  return !aText.IsEmpty() && aText.FindChar('\0') == kNotFound &&
         IsUTF8(aText, false);
}

static bool
ReadText(struct Library* clipboardBase, ULONG aFormat, nsCString& aText)
{
  LONG error = 0;
  LONG length = 0;
  struct TagItem tags[] = {
    { CLP_Charset, MIBENUM_UTF_8 }, { CLP_Format, aFormat },
    { CLP_ReadError, (IPTR)&error },
    { CLP_SizeUnterminated, (IPTR)&length }, { TAG_DONE, 0 }
  };
  char* text = static_cast<char*>(ReadClipTextA(tags));
  if (!text) {
    return false;
  }
  if (!error && length > 0) {
    aText.Assign(text, length);
  }
  FreeClipText(text);
  return !error && length > 0 && ValidText(aText);
}

static bool
TransferText(nsITransferable* aTransferable, const char* aFlavor,
             nsCString& aText)
{
  nsCOMPtr<nsISupports> data;
  uint32_t length = 0;
  if (NS_FAILED(aTransferable->GetTransferData(aFlavor, getter_AddRefs(data),
                                              &length)) || !data || !length) {
    return false;
  }
  if (!strcmp(aFlavor, kTextMime)) {
    nsCOMPtr<nsISupportsCString> string = do_QueryInterface(data);
    if (!string || NS_FAILED(string->GetData(aText)) || aText.Length() != length) {
      return false;
    }
  } else {
    nsCOMPtr<nsISupportsString> string = do_QueryInterface(data);
    nsAutoString text;
    if (!string || NS_FAILED(string->GetData(text)) ||
        text.Length() != length / sizeof(char16_t) || length % sizeof(char16_t)) {
      return false;
    }
    CopyUTF16toUTF8(text, aText);
  }
  return ValidText(aText);
}

nsClipboard::nsClipboard() {}
nsClipboard::~nsClipboard() {}

NS_IMETHODIMP
nsClipboard::SetData(nsITransferable* aTransferable, nsIClipboardOwner* aOwner,
                     int32_t aWhichClipboard)
{
  if (!aTransferable) {
    return NS_ERROR_NULL_POINTER;
  }
  if (aWhichClipboard != kGlobalClipboard) {
    return NS_ERROR_FAILURE;
  }
  // Never use the base class's pointer-identity shortcut: another application
  // may have replaced the native clipboard since the previous call.
  nsCOMPtr<nsITransferable> transferable = aTransferable;
  nsCOMPtr<nsIClipboardOwner> owner = aOwner;
  mTransferable = transferable;
  nsresult rv = SetNativeClipboardData(aWhichClipboard);
  // The native library owns a copy. There is no delayed rendering/cache, and
  // EmptyClipboard is logical only (nsIClipboard.idl): never erase native data
  // on failure, explicit logical empty, or browser shutdown.
  mTransferable = nullptr;
  // Notify after dropping state, so an owner may safely copy again here.
  if (owner) owner->LosingOwnership(transferable);
  return rv;
}

NS_IMETHODIMP
nsClipboard::SetNativeClipboardData(int32_t aWhichClipboard)
{
  if (aWhichClipboard != kGlobalClipboard || !mTransferable) {
    return NS_ERROR_FAILURE;
  }
  // A flavor provider can reenter clipboard code while resolving its data.
  nsCOMPtr<nsITransferable> transferable = mTransferable;
  nsAutoCString plain;
  if (!TransferText(transferable, kUnicodeMime, plain) &&
      !TransferText(transferable, kTextMime, plain)) {
    return NS_ERROR_FAILURE;
  }
  nsAutoCString html;
  bool haveHTML = TransferText(transferable, kHTMLMime, html);
  AutoClipboardLibrary library;
  struct Library* clipboardBase = library.get();
  if (!clipboardBase) {
    return NS_ERROR_NOT_AVAILABLE;
  }
  struct TagItem tags[] = {
    { CLP_Charset, MIBENUM_UTF_8 },
    { CLP_Format, (IPTR)(haveHTML ? CLIPTXTFMT_HTML : CLIPTXTFMT_PLAIN) },
    { CLP_SecondaryData, haveHTML ? (IPTR)html.get() : 0 }, { TAG_DONE, 0 }
  };
  return WriteClipTextA(plain.get(), tags) == 0 ? NS_OK : NS_ERROR_FAILURE;
}

NS_IMETHODIMP
nsClipboard::GetNativeClipboardData(nsITransferable* aTransferable,
                                    int32_t aWhichClipboard)
{
  if (!aTransferable) {
    return NS_ERROR_NULL_POINTER;
  }
  if (aWhichClipboard != kGlobalClipboard) {
    return NS_ERROR_FAILURE;
  }
  nsCOMPtr<nsIArray> flavors;
  nsresult rv = aTransferable->FlavorsTransferableCanImport(getter_AddRefs(flavors));
  if (NS_FAILED(rv) || !flavors) {
    return NS_ERROR_FAILURE;
  }
  AutoClipboardLibrary library;
  struct Library* clipboardBase = library.get();
  if (!clipboardBase) {
    return NS_ERROR_NOT_AVAILABLE;
  }
  uint32_t count = 0;
  flavors->GetLength(&count);
  for (uint32_t i = 0; i < count; ++i) {
    nsCOMPtr<nsISupportsCString> flavor = do_QueryElementAt(flavors, i);
    nsAutoCString name;
    if (!flavor || NS_FAILED(flavor->GetData(name))) {
      continue;
    }
    bool plain = name.EqualsLiteral(kUnicodeMime) || name.EqualsLiteral(kTextMime);
    if (!plain && !name.EqualsLiteral(kHTMLMime)) {
      continue;
    }
    nsAutoCString text;
    if (!ReadText(clipboardBase, plain ? CLIPTXTFMT_PLAIN : CLIPTXTFMT_HTML, text)) {
      continue;
    }
    nsCOMPtr<nsISupports> data;
    uint32_t length;
    if (name.EqualsLiteral(kTextMime)) {
      length = text.Length();
      nsPrimitiveHelpers::CreatePrimitiveForData(name.get(), text.get(), length,
                                                 getter_AddRefs(data));
    } else {
      NS_ConvertUTF8toUTF16 unicode(text);
      length = unicode.Length() * sizeof(char16_t);
      nsPrimitiveHelpers::CreatePrimitiveForData(name.get(), unicode.get(), length,
                                                 getter_AddRefs(data));
    }
    return data ? aTransferable->SetTransferData(name.get(), data, length)
                : NS_ERROR_OUT_OF_MEMORY;
  }
  return NS_ERROR_FAILURE;
}

NS_IMETHODIMP
nsClipboard::HasDataMatchingFlavors(const char** aFlavorList, uint32_t aLength,
                                    int32_t aWhichClipboard, bool* aResult)
{
  if (!aResult || (!aFlavorList && aLength)) {
    return NS_ERROR_NULL_POINTER;
  }
  *aResult = false;
  if (aWhichClipboard != kGlobalClipboard || !aLength) {
    return NS_OK;
  }
  AutoClipboardLibrary library;
  struct Library* clipboardBase = library.get();
  if (!clipboardBase) {
    return NS_ERROR_NOT_AVAILABLE;
  }
  if (GetClipType(0) != CLIPTYPE_TEXT) {
    return NS_OK;
  }
  for (uint32_t i = 0; i < aLength; ++i) {
    const char* name = aFlavorList[i];
    if (!name) {
      continue;
    }
    bool plain = !strcmp(name, kUnicodeMime) || !strcmp(name, kTextMime);
    if (plain || !strcmp(name, kHTMLMime)) {
      nsAutoCString text;
      if (ReadText(clipboardBase, plain ? CLIPTXTFMT_PLAIN : CLIPTXTFMT_HTML, text)) {
        *aResult = true;
        break;
      }
    }
  }
  return NS_OK;
}

NS_IMETHODIMP
nsClipboard::SupportsSelectionClipboard(bool* aResult)
{
  if (!aResult) return NS_ERROR_NULL_POINTER;
  *aResult = false;
  return NS_OK;
}

NS_IMETHODIMP
nsClipboard::SupportsFindClipboard(bool* aResult)
{
  if (!aResult) return NS_ERROR_NULL_POINTER;
  *aResult = false;
  return NS_OK;
}
