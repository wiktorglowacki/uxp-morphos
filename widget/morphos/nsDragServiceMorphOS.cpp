/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsDragServiceMorphOS.h"

#include "nsArrayUtils.h"
#include "nsComponentManagerUtils.h"
#include "nsIFile.h"
#include "nsISupportsPrimitives.h"
#include "nsITransferable.h"
#include "nsNetUtil.h"

/* static */ nsDragServiceMorphOS* nsDragServiceMorphOS::sInstance = nullptr;

NS_IMPL_ISUPPORTS_INHERITED0(nsDragServiceMorphOS, nsBaseDragService)

nsDragServiceMorphOS::nsDragServiceMorphOS()
{
  sInstance = this;
}

nsDragServiceMorphOS::~nsDragServiceMorphOS()
{
  if (sInstance == this) {
    sInstance = nullptr;
  }
}

static void
AddStringFlavor(nsITransferable* aTransferable, const char* aFlavor,
                const nsAString& aValue)
{
  nsCOMPtr<nsISupportsString> str =
    do_CreateInstance(NS_SUPPORTS_STRING_CONTRACTID);
  if (!str) {
    return;
  }
  str->SetData(aValue);
  aTransferable->AddDataFlavor(aFlavor);
  aTransferable->SetTransferData(aFlavor, str,
                                 aValue.Length() * sizeof(char16_t));
}

bool
nsDragServiceMorphOS::BeginExternalFileDrop(
  const nsTArray<nsCString>& aNativePaths)
{
  if (mDoingDrag || aNativePaths.IsEmpty()) {
    return false;
  }

  mExternalDropItems.Clear();

  for (uint32_t i = 0; i < aNativePaths.Length(); ++i) {
    nsCOMPtr<nsIFile> file;
    if (NS_FAILED(NS_NewNativeLocalFile(aNativePaths[i], true,
                                        getter_AddRefs(file))) ||
        !file) {
      continue;
    }

    nsCOMPtr<nsITransferable> trans =
      do_CreateInstance("@mozilla.org/widget/transferable;1");
    if (!trans) {
      continue;
    }
    trans->Init(nullptr);
    trans->AddDataFlavor(kFileMime);
    trans->SetTransferData(kFileMime, file, sizeof(nsIFile*));

    nsAutoCString urlSpec;
    if (NS_SUCCEEDED(NS_GetURLSpecFromFile(file, urlSpec)) &&
        !urlSpec.IsEmpty()) {
      nsAutoString url16;
      CopyUTF8toUTF16(urlSpec, url16);

      nsAutoString leafName;
      file->GetLeafName(leafName);

      nsAutoString mozUrl(url16);
      mozUrl.Append('\n');
      mozUrl.Append(leafName.IsEmpty() ? url16 : leafName);

      AddStringFlavor(trans, kURLMime, mozUrl);
      AddStringFlavor(trans, kURLDataMime, url16);
      AddStringFlavor(trans, kUnicodeMime, url16);
    }

    mExternalDropItems.AppendElement(trans.forget());
  }

  if (mExternalDropItems.IsEmpty()) {
    return false;
  }

  if (NS_FAILED(StartDragSession())) {
    mExternalDropItems.Clear();
    return false;
  }

  mSourceDocument = nullptr;
  mSourceNode = nullptr;
  SetDragAction(DRAGDROP_ACTION_COPY);
  SetCanDrop(false);
  return true;
}

NS_IMETHODIMP
nsDragServiceMorphOS::GetNumDropItems(uint32_t* aNumItems)
{
  if (!aNumItems) {
    return NS_ERROR_INVALID_ARG;
  }
  *aNumItems = mExternalDropItems.Length();
  return NS_OK;
}

NS_IMETHODIMP
nsDragServiceMorphOS::IsDataFlavorSupported(const char* aDataFlavor,
                                            bool* aRetval)
{
  if (!aDataFlavor || !aRetval) {
    return NS_ERROR_INVALID_ARG;
  }
  *aRetval = false;

  for (uint32_t i = 0; i < mExternalDropItems.Length(); ++i) {
    nsCOMPtr<nsIArray> flavors;
    if (NS_FAILED(mExternalDropItems[i]->FlavorsTransferableCanExport(
                    getter_AddRefs(flavors))) ||
        !flavors) {
      continue;
    }
    uint32_t count = 0;
    flavors->GetLength(&count);
    for (uint32_t f = 0; f < count; ++f) {
      nsCOMPtr<nsISupportsCString> flavor = do_QueryElementAt(flavors, f);
      if (!flavor) {
        continue;
      }
      nsAutoCString flavorStr;
      flavor->GetData(flavorStr);
      if (flavorStr.Equals(aDataFlavor)) {
        *aRetval = true;
        return NS_OK;
      }
    }
  }
  return NS_OK;
}

NS_IMETHODIMP
nsDragServiceMorphOS::GetData(nsITransferable* aTransferable,
                              uint32_t aItemIndex)
{
  if (!aTransferable) {
    return NS_ERROR_INVALID_ARG;
  }
  if (aItemIndex >= mExternalDropItems.Length()) {
    return NS_ERROR_FAILURE;
  }

  nsCOMPtr<nsIArray> flavors;
  nsresult rv =
    aTransferable->FlavorsTransferableCanImport(getter_AddRefs(flavors));
  if (NS_FAILED(rv) || !flavors) {
    return NS_ERROR_FAILURE;
  }

  uint32_t count = 0;
  flavors->GetLength(&count);
  for (uint32_t i = 0; i < count; ++i) {
    nsCOMPtr<nsISupportsCString> flavor = do_QueryElementAt(flavors, i);
    if (!flavor) {
      continue;
    }
    nsAutoCString flavorStr;
    flavor->GetData(flavorStr);

    nsCOMPtr<nsISupports> data;
    uint32_t dataLen = 0;
    if (NS_SUCCEEDED(mExternalDropItems[aItemIndex]->GetTransferData(
                       flavorStr.get(), getter_AddRefs(data), &dataLen)) &&
        data) {
      rv = aTransferable->SetTransferData(flavorStr.get(), data, dataLen);
      if (NS_SUCCEEDED(rv)) {
        return NS_OK;
      }
    }
  }
  return NS_ERROR_FAILURE;
}

NS_IMETHODIMP
nsDragServiceMorphOS::EndDragSession(bool aDoneDrag)
{
  mExternalDropItems.Clear();
  return nsBaseDragService::EndDragSession(aDoneDrag);
}

nsresult
nsDragServiceMorphOS::InvokeDragSessionImpl(
  nsIArray* aTransferableArray,
  nsIScriptableRegion* aDragRgn,
  uint32_t aActionType)
{
  // No native drag source on MorphOS: fail the drag instead of pretending a
  // session is running.  nsBaseDragService::GetCurrentSession() then keeps
  // returning null, which is the state the tooltip listener needs.
  MorphOSInputTrace("drag: InvokeDragSessionImpl (unsupported)");
  return NS_ERROR_NOT_IMPLEMENTED;
}
