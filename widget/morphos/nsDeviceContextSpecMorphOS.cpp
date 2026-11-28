/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsDeviceContextSpecMorphOS.h"

#include "mozilla/gfx/PrintTargetPDF.h"
#include "mozilla/gfx/PrintTargetPS.h"
#include "mozilla/Preferences.h"
#include "mozilla/UniquePtr.h"
#include "nsCoord.h"
#include "nsEmbedCID.h"
#include "nsIChannel.h"
#include "nsIContentPolicy.h"
#include "nsIFileStreams.h"
#include "nsIHttpChannel.h"
#include "nsIInputStream.h"
#include "nsILoadInfo.h"
#include "nsIMultiplexInputStream.h"
#include "nsIPrincipal.h"
#include "nsIPromptService.h"
#include "nsIScriptSecurityManager.h"
#include "nsIStreamListener.h"
#include "nsIStringStream.h"
#include "nsIUploadChannel2.h"
#include "nsIURI.h"
#include "nsIWidget.h"
#include "nsNetCID.h"
#include "nsNetUtil.h"
#include "nsPrintfCString.h"
#include "nsReadableUtils.h"
#include "nsServiceManagerUtils.h"
#include "nsStringEnumerator.h"
#include "nsTArray.h"
#include "plstr.h"

#include <algorithm>
#include <stdint.h>
#include <string.h>

// MorphOS SDK headers last so exec/types.h (NULL/TRUE/FALSE) stays isolated.
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <exec/types.h>
#include <intuition/intuition.h>
#include <libraries/asl.h>
#include <utility/tagitem.h>
#include <proto/dos.h>
#include <proto/exec.h>
#define ASL_BASE_NAME aslBase
#include <ppcinline/asl.h>

using namespace mozilla;
using mozilla::gfx::IntSize;
using mozilla::gfx::PrintTarget;
using mozilla::gfx::PrintTargetPDF;
using mozilla::gfx::PrintTargetPS;

namespace {

const char kPrinterSaveToPDF[] = "Save to PDF";
const char kPrinterPS[]        = "MorphOS PostScript (PS:)";
const char kPrinterPRINTER[]   = "MorphOS Printer (PRINTER:)";
const char kIPPPrintersPref[]  = "print.morphos.ipp.printers";

const int32_t kDefaultIPPPort  = 631;
const uint32_t kSpoolBufSize   = 16384;

struct IPPPrinterEntry
{
  nsString name;
  nsCString uri;
};

class AutoAslLibrary
{
public:
  AutoAslLibrary()
    : mBase(OpenLibrary(reinterpret_cast<CONST_STRPTR>("asl.library"), 39))
  {}
  ~AutoAslLibrary()
  {
    if (mBase) {
      CloseLibrary(mBase);
    }
  }
  struct Library* get() const { return mBase; }

private:
  struct Library* mBase;
};

// Suppresses AmigaDOS "Please insert volume" requesters for the current scope.
class AutoSuppressDosRequesters
{
public:
  AutoSuppressDosRequesters()
    : mProc(nullptr)
    , mSaved(nullptr)
  {
    struct Task* task = FindTask(nullptr);
    if (task && task->tc_Node.ln_Type == NT_PROCESS) {
      mProc = reinterpret_cast<struct Process*>(task);
      mSaved = mProc->pr_WindowPtr;
      mProc->pr_WindowPtr = reinterpret_cast<APTR>(-1);
    }
  }

  ~AutoSuppressDosRequesters()
  {
    if (mProc) {
      mProc->pr_WindowPtr = mSaved;
    }
  }

private:
  struct Process* mProc;
  APTR mSaved;
};

// Zero-copy sink used for Print Preview so no temp file touches T: or RAM:.
class NullOutputStream final : public nsIOutputStream
{
public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIOUTPUTSTREAM

private:
  ~NullOutputStream() {}
};

NS_IMPL_ISUPPORTS(NullOutputStream, nsIOutputStream)

NS_IMETHODIMP
NullOutputStream::Close()
{
  return NS_OK;
}

NS_IMETHODIMP
NullOutputStream::Flush()
{
  return NS_OK;
}

NS_IMETHODIMP
NullOutputStream::Write(const char* aBuf, uint32_t aCount, uint32_t* aRetVal)
{
  if (aRetVal) {
    *aRetVal = aCount;
  }
  return NS_OK;
}

NS_IMETHODIMP
NullOutputStream::WriteFrom(nsIInputStream* aFromStream, uint32_t aCount,
                            uint32_t* aRetVal)
{
  return NS_ERROR_NOT_IMPLEMENTED;
}

NS_IMETHODIMP
NullOutputStream::WriteSegments(nsReadSegmentFun aReader, void* aClosure,
                                uint32_t aCount, uint32_t* aRetVal)
{
  return NS_ERROR_NOT_IMPLEMENTED;
}

NS_IMETHODIMP
NullOutputStream::IsNonBlocking(bool* aRetVal)
{
  if (aRetVal) {
    *aRetVal = false;
  }
  return NS_OK;
}

void
ShowPrintError(const nsAString& aMessage)
{
  nsCOMPtr<nsIPromptService> prompt =
    do_GetService(NS_PROMPTSERVICE_CONTRACTID);
  if (prompt) {
    prompt->Alert(nullptr,
                  NS_LITERAL_STRING("Printing Error").get(),
                  PromiseFlatString(aMessage).get());
  }
}

bool
HasAmigaDosDevice(const char* aDevName)
{
  // LockDosList + FindDosEntry probes mounted handlers without starting them
  // or opening a "Please insert volume" requester.
  struct DosList* dl = LockDosList(LDF_DEVICES | LDF_READ);
  if (!dl) {
    return false;
  }
  struct DosList* entry =
    FindDosEntry(dl, reinterpret_cast<CONST_STRPTR>(aDevName), LDF_DEVICES);
  UnLockDosList(LDF_DEVICES | LDF_READ);
  return entry != nullptr;
}

void
ParseIPPPrinters(nsTArray<IPPPrinterEntry>& aOut)
{
  aOut.Clear();

  nsAutoCString pref;
  if (NS_FAILED(mozilla::Preferences::GetCString(kIPPPrintersPref, &pref)) ||
      pref.IsEmpty()) {
    return;
  }

  const char* p = pref.BeginReading();
  const char* end = pref.EndReading();
  while (p < end) {
    const char* semi = p;
    while (semi < end && *semi != ';') {
      ++semi;
    }

    nsAutoCString item(p, semi - p);
    item.Trim(" \t\r\n");
    int32_t eq = item.FindChar('=');
    if (eq > 0) {
      nsAutoCString nameUtf8(Substring(item, 0, eq));
      nsAutoCString uri(Substring(item, eq + 1));
      nameUtf8.Trim(" \t\r\n");
      uri.Trim(" \t\r\n");

      bool validScheme =
        StringBeginsWith(uri, NS_LITERAL_CSTRING("ipp://"),
                         nsCaseInsensitiveCStringComparator()) ||
        StringBeginsWith(uri, NS_LITERAL_CSTRING("ipps://"),
                         nsCaseInsensitiveCStringComparator());

      if (!nameUtf8.IsEmpty() && validScheme) {
        NS_ConvertUTF8toUTF16 name(nameUtf8);
        bool duplicate = name.EqualsASCII(kPrinterSaveToPDF) ||
                         name.EqualsASCII(kPrinterPS) ||
                         name.EqualsASCII(kPrinterPRINTER);
        for (uint32_t i = 0; !duplicate && i < aOut.Length(); ++i) {
          if (aOut[i].name.Equals(name)) {
            duplicate = true;
          }
        }
        if (!duplicate) {
          IPPPrinterEntry* entry = aOut.AppendElement();
          entry->name = name;
          entry->uri = uri;
        }
      }
    }

    p = (semi < end) ? (semi + 1) : end;
  }
}

bool
LookupIPPPrinter(const nsAString& aName, nsACString& aOutUri)
{
  nsTArray<IPPPrinterEntry> entries;
  ParseIPPPrinters(entries);
  for (uint32_t i = 0; i < entries.Length(); ++i) {
    if (entries[i].name.Equals(aName)) {
      aOutUri = entries[i].uri;
      return true;
    }
  }
  return false;
}

void
AppendU16BE(nsACString& aBuf, uint16_t aVal)
{
  char b[2] = {
    static_cast<char>((aVal >> 8) & 0xff),
    static_cast<char>(aVal & 0xff),
  };
  aBuf.Append(b, 2);
}

void
AppendU32BE(nsACString& aBuf, uint32_t aVal)
{
  char b[4] = {
    static_cast<char>((aVal >> 24) & 0xff),
    static_cast<char>((aVal >> 16) & 0xff),
    static_cast<char>((aVal >> 8) & 0xff),
    static_cast<char>(aVal & 0xff),
  };
  aBuf.Append(b, 4);
}

void
AppendIPPStringAttr(nsACString& aBuf, uint8_t aTag,
                    const char* aName, const nsACString& aValue)
{
  uint16_t nameLen = static_cast<uint16_t>(std::min<size_t>(strlen(aName), 0xffff));
  uint16_t valLen = static_cast<uint16_t>(std::min<uint32_t>(aValue.Length(), 0xffff));
  aBuf.Append(static_cast<char>(aTag));
  AppendU16BE(aBuf, nameLen);
  aBuf.Append(aName, nameLen);
  AppendU16BE(aBuf, valLen);
  aBuf.Append(aValue.BeginReading(), valLen);
}

void
AppendIPPIntAttr(nsACString& aBuf, uint8_t aTag,
                 const char* aName, int32_t aValue)
{
  uint16_t nameLen = static_cast<uint16_t>(std::min<size_t>(strlen(aName), 0xffff));
  aBuf.Append(static_cast<char>(aTag));
  AppendU16BE(aBuf, nameLen);
  aBuf.Append(aName, nameLen);
  AppendU16BE(aBuf, 4);
  AppendU32BE(aBuf, static_cast<uint32_t>(aValue));
}

// RFC 8010 / 8011 IPP/1.1 Print-Job header preceding the raw PDF stream.
void
BuildIPPPrintJobHeader(const nsACString& aPrinterUri,
                       const nsACString& aJobName,
                       int32_t aCopies,
                       bool aInColor,
                       nsACString& aOut)
{
  static uint32_t sRequestId = 0;
  uint32_t reqId = ++sRequestId;
  if (reqId == 0) {
    reqId = ++sRequestId;
  }

  aOut.Truncate();
  // IPP/1.1 (0x0101), operation Print-Job (0x0002), request-id.
  AppendU16BE(aOut, 0x0101);
  AppendU16BE(aOut, 0x0002);
  AppendU32BE(aOut, reqId);

  // Operation attributes group (0x01). RFC 8011 requires charset then language first.
  aOut.Append(static_cast<char>(0x01));
  AppendIPPStringAttr(aOut, 0x47, "attributes-charset",
                      NS_LITERAL_CSTRING("utf-8"));
  AppendIPPStringAttr(aOut, 0x48, "attributes-natural-language",
                      NS_LITERAL_CSTRING("en"));
  AppendIPPStringAttr(aOut, 0x45, "printer-uri", aPrinterUri);
  AppendIPPStringAttr(aOut, 0x42, "requesting-user-name",
                      NS_LITERAL_CSTRING("morphos"));

  nsAutoCString jobName(aJobName);
  if (jobName.IsEmpty()) {
    jobName.AssignLiteral("BlueFox Document");
  } else if (jobName.Length() > 255) {
    // RFC 8011 name max length is 255 octets; avoid splitting a UTF-8 sequence.
    uint32_t cut = 255;
    while (cut > 0 && (static_cast<uint8_t>(jobName[cut]) & 0xc0) == 0x80) {
      --cut;
    }
    jobName.Truncate(cut);
  }
  AppendIPPStringAttr(aOut, 0x42, "job-name", jobName);
  AppendIPPStringAttr(aOut, 0x49, "document-format",
                      NS_LITERAL_CSTRING("application/pdf"));

  // Job template attributes group (0x02).
  aOut.Append(static_cast<char>(0x02));
  AppendIPPIntAttr(aOut, 0x21, "copies", std::max<int32_t>(1, aCopies));
  AppendIPPStringAttr(aOut, 0x44, "print-color-mode",
                      aInColor ? NS_LITERAL_CSTRING("color")
                               : NS_LITERAL_CSTRING("monochrome"));

  // End-of-attributes delimiter (0x03); PDF document bytes follow immediately.
  aOut.Append(static_cast<char>(0x03));
}

class IPPJobListener final : public nsIStreamListener
{
public:
  IPPJobListener(nsIFile* aSpoolFile,
                 nsIFileInputStream* aFileStream,
                 const nsAString& aPrinterName,
                 const nsACString& aPrinterUri)
    : mSpoolFile(aSpoolFile)
    , mFileStream(aFileStream)
    , mPrinterName(aPrinterName)
    , mPrinterUri(aPrinterUri)
    , mHeaderBytes(0)
  {
    memset(mHeaderBuf, 0, sizeof(mHeaderBuf));
  }

  NS_DECL_ISUPPORTS
  NS_DECL_NSIREQUESTOBSERVER
  NS_DECL_NSISTREAMLISTENER

private:
  ~IPPJobListener()
  {
    CleanupSpoolFile();
  }

  void CleanupSpoolFile()
  {
    // AmigaDOS DeleteFile fails with ERROR_OBJECT_IN_USE if a handle is open.
    if (mFileStream) {
      mFileStream->Close();
      mFileStream = nullptr;
    }
    if (mSpoolFile) {
      mSpoolFile->Remove(false);
      mSpoolFile = nullptr;
    }
  }

  nsCOMPtr<nsIFile> mSpoolFile;
  nsCOMPtr<nsIFileInputStream> mFileStream;
  nsString mPrinterName;
  nsCString mPrinterUri;
  uint8_t mHeaderBuf[8];
  uint32_t mHeaderBytes;
};

NS_IMPL_ISUPPORTS(IPPJobListener, nsIStreamListener, nsIRequestObserver)

NS_IMETHODIMP
IPPJobListener::OnStartRequest(nsIRequest* aRequest, nsISupports* aContext)
{
  mHeaderBytes = 0;
  return NS_OK;
}

NS_IMETHODIMP
IPPJobListener::OnDataAvailable(nsIRequest* aRequest, nsISupports* aContext,
                                nsIInputStream* aInputStream, uint64_t aOffset,
                                uint32_t aCount)
{
  uint32_t remaining = aCount;
  char scratch[512];

  while (remaining > 0) {
    uint32_t toRead = std::min<uint32_t>(remaining, sizeof(scratch));
    uint32_t didRead = 0;
    nsresult rv = aInputStream->Read(scratch, toRead, &didRead);
    if (NS_FAILED(rv) || didRead == 0) {
      return NS_FAILED(rv) ? rv : NS_OK;
    }

    if (mHeaderBytes < sizeof(mHeaderBuf)) {
      uint32_t take = std::min<uint32_t>(didRead, sizeof(mHeaderBuf) - mHeaderBytes);
      memcpy(mHeaderBuf + mHeaderBytes, scratch, take);
      mHeaderBytes += take;
    }

    remaining -= didRead;
  }

  return NS_OK;
}

NS_IMETHODIMP
IPPJobListener::OnStopRequest(nsIRequest* aRequest, nsISupports* aContext,
                              nsresult aStatusCode)
{
  CleanupSpoolFile();

  if (NS_FAILED(aStatusCode)) {
    nsAutoString msg;
    msg.AppendLiteral("Failed to send print job to \"");
    msg.Append(mPrinterName);
    msg.AppendLiteral("\" (");
    AppendUTF8toUTF16(mPrinterUri, msg);
    msg.AppendLiteral("): network error 0x");
    msg.AppendInt(static_cast<uint32_t>(aStatusCode), 16);
    msg.Append('.');
    ShowPrintError(msg);
    return NS_OK;
  }

  uint32_t httpStatus = 0;
  nsCOMPtr<nsIHttpChannel> httpChannel = do_QueryInterface(aRequest);
  if (httpChannel) {
    httpChannel->GetResponseStatus(&httpStatus);
  }

  if (httpStatus < 200 || httpStatus >= 300) {
    nsAutoString msg;
    msg.AppendLiteral("IPP printer \"");
    msg.Append(mPrinterName);
    msg.AppendLiteral("\" returned HTTP status ");
    msg.AppendInt(httpStatus);
    msg.Append('.');
    ShowPrintError(msg);
    return NS_OK;
  }

  if (mHeaderBytes < 4) {
    nsAutoString msg;
    msg.AppendLiteral("IPP printer \"");
    msg.Append(mPrinterName);
    msg.AppendLiteral("\" returned a truncated IPP response.");
    ShowPrintError(msg);
    return NS_OK;
  }

  uint16_t ippStatus =
    (static_cast<uint16_t>(mHeaderBuf[2]) << 8) |
    static_cast<uint16_t>(mHeaderBuf[3]);
  if (ippStatus >= 0x0400) {
    nsAutoString msg;
    msg.AppendLiteral("IPP printer \"");
    msg.Append(mPrinterName);
    msg.AppendLiteral("\" rejected the job (IPP status 0x");
    AppendUTF8toUTF16(nsPrintfCString("%04x", ippStatus), msg);
    msg.AppendLiteral(").");
    ShowPrintError(msg);
  }

  return NS_OK;
}

} // anonymous namespace

NS_IMPL_ISUPPORTS(nsDeviceContextSpecMorphOS, nsIDeviceContextSpec)

nsDeviceContextSpecMorphOS::nsDeviceContextSpecMorphOS()
  : mMode(OutputMode::SaveToPDF)
  , mPageCount(0)
  , mAborted(false)
{
}

nsDeviceContextSpecMorphOS::~nsDeviceContextSpecMorphOS()
{
  CleanupSpoolFile();
}

void
nsDeviceContextSpecMorphOS::CleanupSpoolFile()
{
  if (mOutputStream) {
    mOutputStream->Close();
    mOutputStream = nullptr;
  }
  if (mSpoolFile) {
    mSpoolFile->Remove(false);
    mSpoolFile = nullptr;
  }
}

nsresult
nsDeviceContextSpecMorphOS::PromptSavePDF(nsIWidget* aWidget, nsIFile** aOutFile)
{
  NS_ENSURE_ARG_POINTER(aOutFile);
  *aOutFile = nullptr;

  AutoAslLibrary asl;
  struct Library* aslBase = asl.get();
  if (!aslBase) {
    return NS_ERROR_FAILURE;
  }

  struct Window* parentWin = nullptr;
  if (aWidget) {
    parentWin = static_cast<struct Window*>(aWidget->GetNativeData(NS_NATIVE_WINDOW));
    if (!parentWin) {
      nsIWidget* top = aWidget->GetTopLevelWidget();
      if (top) {
        parentWin = static_cast<struct Window*>(top->GetNativeData(NS_NATIVE_WINDOW));
      }
    }
  }

  // ASLFR_PrivateIDCMP gives ASL its own IDCMP port so nsWindow's shared
  // IDCMP port and WA_SimpleRefresh messages are never disturbed.
  struct TagItem tags[] = {
    { ASLFR_TitleText, reinterpret_cast<IPTR>("Save PDF As...") },
    { ASLFR_DoSaveMode, TRUE },
    { ASLFR_RejectIcons, TRUE },
    { ASLFR_PrivateIDCMP, TRUE },
    { ASLFR_InitialDrawer, reinterpret_cast<IPTR>("RAM:") },
    { ASLFR_InitialFile, reinterpret_cast<IPTR>("page.pdf") },
    { static_cast<Tag>(parentWin ? ASLFR_Window : TAG_IGNORE),
      reinterpret_cast<IPTR>(parentWin) },
    { static_cast<Tag>(parentWin ? ASLFR_SleepWindow : TAG_IGNORE), TRUE },
    { TAG_DONE, 0 },
  };
  struct FileRequester* req = static_cast<struct FileRequester*>(
    AllocAslRequest(ASL_FileRequest, tags));
  if (!req) {
    return NS_ERROR_OUT_OF_MEMORY;
  }

  BOOL accepted = AslRequest(req, nullptr);
  if (!accepted || !req->fr_File || req->fr_File[0] == '\0') {
    FreeAslRequest(req);
    return NS_ERROR_ABORT;
  }

  char pathBuf[1024];
  pathBuf[0] = '\0';
  if (req->fr_Drawer && req->fr_Drawer[0] != '\0') {
    PL_strncpyz(pathBuf, reinterpret_cast<const char*>(req->fr_Drawer),
                sizeof(pathBuf));
  }
  BOOL joined = AddPart(reinterpret_cast<STRPTR>(pathBuf),
                        reinterpret_cast<CONST_STRPTR>(req->fr_File),
                        sizeof(pathBuf));
  FreeAslRequest(req);

  if (!joined || pathBuf[0] == '\0') {
    return NS_ERROR_FAILURE;
  }

  return NS_NewNativeLocalFile(nsDependentCString(pathBuf), false, aOutFile);
}

nsresult
nsDeviceContextSpecMorphOS::CreateSpoolFile(const char* aExtension)
{
  CleanupSpoolFile();
  AutoSuppressDosRequesters noReq;

  nsCOMPtr<nsIFile> spoolFile;
  nsresult rv = NS_NewNativeLocalFile(NS_LITERAL_CSTRING("T:"), false,
                                      getter_AddRefs(spoolFile));
  if (NS_SUCCEEDED(rv)) {
    nsAutoCString leaf;
    leaf.AppendLiteral("bluefox-print.");
    leaf.Append(aExtension);
    rv = spoolFile->AppendNative(leaf);
    if (NS_SUCCEEDED(rv)) {
      rv = spoolFile->CreateUnique(nsIFile::NORMAL_FILE_TYPE, 0600);
    }
  }

  if (NS_FAILED(rv)) {
    spoolFile = nullptr;
    rv = NS_NewNativeLocalFile(NS_LITERAL_CSTRING("RAM:"), false,
                               getter_AddRefs(spoolFile));
    NS_ENSURE_SUCCESS(rv, rv);
    nsAutoCString leaf;
    leaf.AppendLiteral("bluefox-print.");
    leaf.Append(aExtension);
    rv = spoolFile->AppendNative(leaf);
    NS_ENSURE_SUCCESS(rv, rv);
    rv = spoolFile->CreateUnique(nsIFile::NORMAL_FILE_TYPE, 0600);
    NS_ENSURE_SUCCESS(rv, rv);
  }

  mSpoolFile = spoolFile;
  return NS_OK;
}

NS_IMETHODIMP
nsDeviceContextSpecMorphOS::Init(nsIWidget* aWidget,
                                 nsIPrintSettings* aPS,
                                 bool aIsPrintPreview)
{
  NS_ENSURE_ARG_POINTER(aPS);

  CleanupSpoolFile();
  mDestFile = nullptr;
  mPrintSettings = aPS;
  mPrinterName.Truncate();
  mIppUri.Truncate();
  mTitle.Truncate();
  mPageCount = 0;
  mAborted = false;

  if (aIsPrintPreview) {
    mMode = OutputMode::Preview;
    return NS_OK;
  }

  bool printToFile = false;
  aPS->GetPrintToFile(&printToFile);

  nsXPIDLString printerName;
  aPS->GetPrinterName(getter_Copies(printerName));
  if (printerName) {
    mPrinterName.Assign(printerName);
  }

  nsXPIDLString toFileName;
  aPS->GetToFileName(getter_Copies(toFileName));

  if (printToFile) {
    mMode = OutputMode::SaveToPDF;
  } else if (mPrinterName.EqualsASCII(kPrinterPS)) {
    mMode = OutputMode::NativePS;
  } else if (mPrinterName.EqualsASCII(kPrinterPRINTER)) {
    mMode = OutputMode::NativePrinter;
  } else if (!mPrinterName.IsEmpty() &&
             LookupIPPPrinter(mPrinterName, mIppUri)) {
    mMode = OutputMode::IPP;
  } else {
    mMode = OutputMode::SaveToPDF;
  }

  if (mMode == OutputMode::SaveToPDF) {
    if (printToFile && toFileName && toFileName[0] != '\0') {
      return NS_NewLocalFile(toFileName, false, getter_AddRefs(mDestFile));
    }
    return PromptSavePDF(aWidget, getter_AddRefs(mDestFile));
  }

  return NS_OK;
}

already_AddRefed<PrintTarget>
nsDeviceContextSpecMorphOS::MakePrintTarget()
{
  if (!mPrintSettings) {
    return nullptr;
  }

  double width = 0.0;
  double height = 0.0;
  mPrintSettings->GetEffectivePageSize(&width, &height);

  width /= TWIPS_PER_POINT_FLOAT;
  height /= TWIPS_PER_POINT_FLOAT;
  IntSize size(std::max<int32_t>(1, static_cast<int32_t>(width)),
               std::max<int32_t>(1, static_cast<int32_t>(height)));

  if (mMode == OutputMode::Preview) {
    RefPtr<NullOutputStream> nullStream = new NullOutputStream();
    return PrintTargetPDF::CreateOrNull(nullStream, size);
  }

  nsCOMPtr<nsIFile> targetFile;
  if (mMode == OutputMode::SaveToPDF) {
    targetFile = mDestFile;
  } else {
    const char* ext = (mMode == OutputMode::IPP) ? "pdf" : "ps";
    if (NS_FAILED(CreateSpoolFile(ext))) {
      return nullptr;
    }
    targetFile = mSpoolFile;
  }

  if (!targetFile) {
    return nullptr;
  }

  nsresult rv;
  nsCOMPtr<nsIFileOutputStream> stream =
    do_CreateInstance(NS_LOCALFILEOUTPUTSTREAM_CONTRACTID, &rv);
  if (NS_FAILED(rv) || !stream) {
    return nullptr;
  }

  rv = stream->Init(targetFile, -1, -1, 0);
  if (NS_FAILED(rv)) {
    CleanupSpoolFile();
    return nullptr;
  }
  mOutputStream = stream;

  RefPtr<PrintTarget> target;
  if (mMode == OutputMode::SaveToPDF || mMode == OutputMode::IPP) {
    target = PrintTargetPDF::CreateOrNull(stream, size);
  } else {
    int32_t orientation = nsIPrintSettings::kPortraitOrientation;
    mPrintSettings->GetOrientation(&orientation);
    target = PrintTargetPS::CreateOrNull(
      stream, size,
      orientation == nsIPrintSettings::kLandscapeOrientation
        ? PrintTargetPS::LANDSCAPE
        : PrintTargetPS::PORTRAIT);
  }

  if (!target) {
    CleanupSpoolFile();
    return nullptr;
  }
  return target.forget();
}

NS_IMETHODIMP
nsDeviceContextSpecMorphOS::BeginDocument(const nsAString& aTitle,
                                          const nsAString& aPrintToFileName,
                                          int32_t aStartPage,
                                          int32_t aEndPage)
{
  mTitle.Truncate();
  CopyUTF16toUTF8(aTitle, mTitle);
  mPageCount = 0;
  mAborted = false;
  return NS_OK;
}

NS_IMETHODIMP
nsDeviceContextSpecMorphOS::EndPage()
{
  ++mPageCount;
  return NS_OK;
}

NS_IMETHODIMP
nsDeviceContextSpecMorphOS::AbortDocument()
{
  mAborted = true;
  CleanupSpoolFile();
  return NS_OK;
}

nsresult
nsDeviceContextSpecMorphOS::SendSpoolToDevice(const char* aDeviceName)
{
  if (!mSpoolFile) {
    return NS_ERROR_FAILURE;
  }

  nsAutoCString spoolPath;
  nsresult rv = mSpoolFile->GetNativePath(spoolPath);
  if (NS_FAILED(rv)) {
    CleanupSpoolFile();
    return rv;
  }

  int32_t copies = 1;
  if (mPrintSettings) {
    mPrintSettings->GetNumCopies(&copies);
  }
  copies = std::max<int32_t>(1, std::min<int32_t>(copies, 99));

  UniquePtr<char[]> buf = MakeUnique<char[]>(kSpoolBufSize);
  bool ok = true;

  {
    AutoSuppressDosRequesters noReq;

    for (int32_t c = 0; ok && c < copies; ++c) {
      BPTR srcFh = Open(reinterpret_cast<CONST_STRPTR>(spoolPath.get()),
                        MODE_OLDFILE);
      if (!srcFh) {
        ok = false;
        break;
      }

      BPTR dstFh = Open(reinterpret_cast<CONST_STRPTR>(aDeviceName),
                        MODE_NEWFILE);
      if (!dstFh) {
        Close(srcFh);
        ok = false;
        break;
      }

      for (;;) {
        LONG got = Read(srcFh, buf.get(), kSpoolBufSize);
        if (got < 0) {
          ok = false;
          break;
        }
        if (got == 0) {
          break;
        }
        if (Write(dstFh, buf.get(), got) != got) {
          ok = false;
          break;
        }
      }

      Close(dstFh);
      Close(srcFh);
    }
  }

  CleanupSpoolFile();

  if (!ok) {
    nsAutoString msg;
    msg.AppendLiteral("Failed to write print job to ");
    AppendASCIItoUTF16(aDeviceName, msg);
    msg.Append('.');
    ShowPrintError(msg);
    return NS_ERROR_FAILURE;
  }

  return NS_OK;
}

static bool
HasExplicitAuthorityPort(const nsACString& aUri, uint32_t aSchemePrefixLen)
{
  const char* data = aUri.BeginReading();
  const uint32_t len = aUri.Length();
  if (aSchemePrefixLen >= len) {
    return false;
  }

  uint32_t authEnd = aSchemePrefixLen;
  while (authEnd < len && data[authEnd] != '/' && data[authEnd] != '?' &&
         data[authEnd] != '#') {
    ++authEnd;
  }

  uint32_t hostStart = aSchemePrefixLen;
  for (uint32_t i = aSchemePrefixLen; i < authEnd; ++i) {
    if (data[i] == '@') {
      hostStart = i + 1;
    }
  }
  if (hostStart >= authEnd) {
    return false;
  }

  uint32_t colonPos = authEnd;
  if (data[hostStart] == '[') {
    uint32_t closeBracket = hostStart + 1;
    while (closeBracket < authEnd && data[closeBracket] != ']') {
      ++closeBracket;
    }
    if (closeBracket + 1 < authEnd && data[closeBracket + 1] == ':') {
      colonPos = closeBracket + 1;
    }
  } else {
    for (uint32_t i = hostStart; i < authEnd; ++i) {
      if (data[i] == ':') {
        colonPos = i;
        break;
      }
    }
  }

  if (colonPos + 1 >= authEnd) {
    return false;
  }
  for (uint32_t i = colonPos + 1; i < authEnd; ++i) {
    if (data[i] < '0' || data[i] > '9') {
      return false;
    }
  }
  return true;
}

nsresult
nsDeviceContextSpecMorphOS::SendSpoolToIPP()
{
  if (!mSpoolFile || mIppUri.IsEmpty()) {
    CleanupSpoolFile();
    return NS_ERROR_FAILURE;
  }

  // Convert ipp:// -> http:// and ipps:// -> https:// for Necko transport;
  // printer-uri in the IPP payload keeps the original ipp(s):// URI.
  nsAutoCString transportSpec;
  uint32_t schemePrefixLen = 0;
  if (StringBeginsWith(mIppUri, NS_LITERAL_CSTRING("ipps://"),
                       nsCaseInsensitiveCStringComparator())) {
    transportSpec.AssignLiteral("https://");
    schemePrefixLen = 7;
    transportSpec.Append(Substring(mIppUri, schemePrefixLen));
  } else if (StringBeginsWith(mIppUri, NS_LITERAL_CSTRING("ipp://"),
                              nsCaseInsensitiveCStringComparator())) {
    transportSpec.AssignLiteral("http://");
    schemePrefixLen = 6;
    transportSpec.Append(Substring(mIppUri, schemePrefixLen));
  } else {
    CleanupSpoolFile();
    return NS_ERROR_MALFORMED_URI;
  }

  nsCOMPtr<nsIURI> httpUri;
  nsresult rv = NS_NewURI(getter_AddRefs(httpUri), transportSpec);
  if (NS_FAILED(rv) || !httpUri) {
    CleanupSpoolFile();
    return NS_FAILED(rv) ? rv : NS_ERROR_MALFORMED_URI;
  }

  // Only apply IPP's default port when the URI omitted one; Necko normalizes
  // explicit :80/:443 on http(s):// to GetPort() == -1.
  int32_t port = -1;
  if (!HasExplicitAuthorityPort(mIppUri, schemePrefixLen) &&
      NS_SUCCEEDED(httpUri->GetPort(&port)) && port == -1) {
    httpUri->SetPort(kDefaultIPPPort);
  }

  int32_t copies = 1;
  bool inColor = true;
  if (mPrintSettings) {
    mPrintSettings->GetNumCopies(&copies);
    mPrintSettings->GetPrintInColor(&inColor);
  }

  nsAutoCString ippHeader;
  BuildIPPPrintJobHeader(mIppUri, mTitle, copies, inColor, ippHeader);

  int64_t pdfSize = 0;
  rv = mSpoolFile->GetFileSize(&pdfSize);
  if (NS_FAILED(rv) || pdfSize <= 0) {
    CleanupSpoolFile();
    return NS_FAILED(rv) ? rv : NS_ERROR_FAILURE;
  }

  nsCOMPtr<nsIStringInputStream> headerStream =
    do_CreateInstance("@mozilla.org/io/string-input-stream;1", &rv);
  if (NS_FAILED(rv) || !headerStream) {
    CleanupSpoolFile();
    return NS_FAILED(rv) ? rv : NS_ERROR_FAILURE;
  }
  rv = headerStream->SetData(ippHeader.get(),
                             static_cast<int32_t>(ippHeader.Length()));
  if (NS_FAILED(rv)) {
    CleanupSpoolFile();
    return rv;
  }

  nsCOMPtr<nsIFileInputStream> fileStream =
    do_CreateInstance(NS_LOCALFILEINPUTSTREAM_CONTRACTID, &rv);
  if (NS_FAILED(rv) || !fileStream) {
    CleanupSpoolFile();
    return NS_FAILED(rv) ? rv : NS_ERROR_FAILURE;
  }
  rv = fileStream->Init(mSpoolFile, -1, -1, nsIFileInputStream::CLOSE_ON_EOF);
  if (NS_FAILED(rv)) {
    CleanupSpoolFile();
    return rv;
  }

  nsCOMPtr<nsIMultiplexInputStream> multiplex =
    do_CreateInstance("@mozilla.org/io/multiplex-input-stream;1", &rv);
  if (NS_FAILED(rv) || !multiplex) {
    fileStream->Close();
    CleanupSpoolFile();
    return NS_FAILED(rv) ? rv : NS_ERROR_FAILURE;
  }
  multiplex->AppendStream(headerStream);
  multiplex->AppendStream(fileStream);

  nsCOMPtr<nsIScriptSecurityManager> ssm =
    do_GetService(NS_SCRIPTSECURITYMANAGER_CONTRACTID, &rv);
  nsCOMPtr<nsIPrincipal> sysPrincipal;
  if (NS_SUCCEEDED(rv) && ssm) {
    rv = ssm->GetSystemPrincipal(getter_AddRefs(sysPrincipal));
  }
  if (NS_FAILED(rv) || !sysPrincipal) {
    fileStream->Close();
    CleanupSpoolFile();
    return NS_FAILED(rv) ? rv : NS_ERROR_FAILURE;
  }

  nsCOMPtr<nsIChannel> channel;
  rv = NS_NewChannel(getter_AddRefs(channel),
                     httpUri,
                     sysPrincipal,
                     nsILoadInfo::SEC_ALLOW_CROSS_ORIGIN_DATA_IS_NULL,
                     nsIContentPolicy::TYPE_OTHER);
  if (NS_FAILED(rv) || !channel) {
    fileStream->Close();
    CleanupSpoolFile();
    return NS_FAILED(rv) ? rv : NS_ERROR_FAILURE;
  }

  nsCOMPtr<nsIUploadChannel2> uploadChannel = do_QueryInterface(channel);
  if (!uploadChannel) {
    fileStream->Close();
    CleanupSpoolFile();
    return NS_ERROR_NO_INTERFACE;
  }

  int64_t totalLen = static_cast<int64_t>(ippHeader.Length()) + pdfSize;
  rv = uploadChannel->ExplicitSetUploadStream(
    multiplex,
    NS_LITERAL_CSTRING("application/ipp"),
    totalLen,
    NS_LITERAL_CSTRING("POST"),
    false);
  if (NS_FAILED(rv)) {
    fileStream->Close();
    CleanupSpoolFile();
    return rv;
  }

  RefPtr<IPPJobListener> listener =
    new IPPJobListener(mSpoolFile, fileStream, mPrinterName, mIppUri);
  rv = channel->AsyncOpen2(listener);
  if (NS_FAILED(rv)) {
    // Listener destructor closes fileStream and removes mSpoolFile.
    mSpoolFile = nullptr;
    nsAutoString msg;
    msg.AppendLiteral("Failed to open connection to IPP printer \"");
    msg.Append(mPrinterName);
    msg.AppendLiteral("\".");
    ShowPrintError(msg);
    return rv;
  }

  // Ownership of temp spool cleanup now belongs to IPPJobListener.
  mSpoolFile = nullptr;
  return NS_OK;
}

NS_IMETHODIMP
nsDeviceContextSpecMorphOS::EndDocument()
{
  if (mOutputStream) {
    mOutputStream->Close();
    mOutputStream = nullptr;
  }

  if (mMode == OutputMode::Preview) {
    return NS_OK;
  }

  if (mAborted || mPageCount == 0) {
    CleanupSpoolFile();
    if (mMode == OutputMode::SaveToPDF && mDestFile) {
      mDestFile->Remove(false);
    }
    return NS_OK;
  }

  switch (mMode) {
    case OutputMode::SaveToPDF:
      return NS_OK;
    case OutputMode::NativePS:
      return SendSpoolToDevice("PS:");
    case OutputMode::NativePrinter:
      return SendSpoolToDevice("PRINTER:");
    case OutputMode::IPP:
      return SendSpoolToIPP();
    case OutputMode::Preview:
      return NS_OK;
  }

  return NS_OK;
}

NS_IMPL_ISUPPORTS(nsPrinterEnumeratorMorphOS, nsIPrinterEnumerator)

NS_IMETHODIMP
nsPrinterEnumeratorMorphOS::GetDefaultPrinterName(char16_t** aDefaultPrinterName)
{
  NS_ENSURE_ARG_POINTER(aDefaultPrinterName);
  *aDefaultPrinterName = ToNewUnicode(NS_LITERAL_STRING("Save to PDF"));
  return *aDefaultPrinterName ? NS_OK : NS_ERROR_OUT_OF_MEMORY;
}

NS_IMETHODIMP
nsPrinterEnumeratorMorphOS::InitPrintSettingsFromPrinter(
  const char16_t* aPrinterName, nsIPrintSettings* aPrintSettings)
{
  NS_ENSURE_ARG_POINTER(aPrintSettings);

  nsDependentString name(aPrinterName ? aPrinterName : u"");
  if (name.EqualsASCII(kPrinterPS) || name.EqualsASCII(kPrinterPRINTER)) {
    aPrintSettings->SetOutputFormat(nsIPrintSettings::kOutputFormatPS);
  } else {
    aPrintSettings->SetOutputFormat(nsIPrintSettings::kOutputFormatPDF);
  }

  aPrintSettings->SetPrintToFile(false);
  aPrintSettings->SetIsInitializedFromPrinter(true);
  return NS_OK;
}

NS_IMETHODIMP
nsPrinterEnumeratorMorphOS::GetPrinterNameList(
  nsIStringEnumerator** aPrinterNameList)
{
  NS_ENSURE_ARG_POINTER(aPrinterNameList);

  auto* printers = new nsTArray<nsString>();
  printers->AppendElement(NS_LITERAL_STRING("Save to PDF"));

  if (HasAmigaDosDevice("PS")) {
    printers->AppendElement(NS_LITERAL_STRING("MorphOS PostScript (PS:)"));
  }
  if (HasAmigaDosDevice("PRINTER")) {
    printers->AppendElement(NS_LITERAL_STRING("MorphOS Printer (PRINTER:)"));
  }

  nsTArray<IPPPrinterEntry> ippPrinters;
  ParseIPPPrinters(ippPrinters);
  for (uint32_t i = 0; i < ippPrinters.Length(); ++i) {
    printers->AppendElement(ippPrinters[i].name);
  }

  nsresult rv = NS_NewAdoptingStringEnumerator(aPrinterNameList, printers);
  if (NS_FAILED(rv)) {
    delete printers;
  }
  return rv;
}
