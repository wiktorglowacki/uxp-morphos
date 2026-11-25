/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nsDeviceContextSpecMorphOS_h___
#define nsDeviceContextSpecMorphOS_h___

#include "mozilla/Attributes.h"
#include "nsCOMPtr.h"
#include "nsIDeviceContextSpec.h"
#include "nsIFile.h"
#include "nsIOutputStream.h"
#include "nsIPrinterEnumerator.h"
#include "nsIPrintSettings.h"
#include "nsString.h"

class nsDeviceContextSpecMorphOS final : public nsIDeviceContextSpec
{
public:
  nsDeviceContextSpecMorphOS();

  NS_DECL_ISUPPORTS

  already_AddRefed<PrintTarget> MakePrintTarget() override;

  NS_IMETHOD Init(nsIWidget* aWidget,
                  nsIPrintSettings* aPS,
                  bool aIsPrintPreview) override;
  NS_IMETHOD BeginDocument(const nsAString& aTitle,
                           const nsAString& aPrintToFileName,
                           int32_t aStartPage,
                           int32_t aEndPage) override;
  NS_IMETHOD EndDocument() override;
  NS_IMETHOD AbortDocument() override;
  NS_IMETHOD BeginPage() override { return NS_OK; }
  NS_IMETHOD EndPage() override;

private:
  enum class OutputMode : uint8_t {
    Preview,
    SaveToPDF,
    NativePS,
    NativePrinter,
    IPP,
  };

  ~nsDeviceContextSpecMorphOS();

  nsresult PromptSavePDF(nsIWidget* aWidget, nsIFile** aOutFile);
  nsresult CreateSpoolFile(const char* aExtension);
  nsresult SendSpoolToDevice(const char* aDeviceName);
  nsresult SendSpoolToIPP();
  void CleanupSpoolFile();

  nsCOMPtr<nsIPrintSettings> mPrintSettings;
  nsCOMPtr<nsIFile> mDestFile;
  nsCOMPtr<nsIFile> mSpoolFile;
  nsCOMPtr<nsIOutputStream> mOutputStream;
  OutputMode mMode;
  nsString mPrinterName;
  nsCString mIppUri;
  nsCString mTitle;
  uint32_t mPageCount;
  bool mAborted;
};

class nsPrinterEnumeratorMorphOS final : public nsIPrinterEnumerator
{
public:
  nsPrinterEnumeratorMorphOS() {}

  NS_DECL_ISUPPORTS
  NS_DECL_NSIPRINTERENUMERATOR

private:
  ~nsPrinterEnumeratorMorphOS() {}
};

#endif /* !nsDeviceContextSpecMorphOS_h___ */
