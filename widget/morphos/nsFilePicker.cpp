/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsFilePicker.h"

#include "MorphOSMUI.h"
#include "nsArrayEnumerator.h"
#include "nsIFile.h"
#include "nsIURI.h"
#include "nsIWidget.h"
#include "nsNativeCharsetUtils.h"
#include "nsNetUtil.h"
#include "nsReadableUtils.h"
#include "nsXPCOM.h"

// SDK headers last: exec/types.h defines NULL/TRUE/FALSE, and -D_NO_PPCINLINE
// leaves clib prototypes in place while ppcinline/asl.h dispatches via aslBase.
#include <proto/exec.h>
#include <proto/dos.h>
#include <libraries/asl.h>
#include <utility/tagitem.h>
#include <workbench/startup.h>
#define ASL_BASE_NAME aslBase
#include <ppcinline/asl.h>

nsIFile* nsFilePicker::sPrevDisplayDirectory = nullptr;

namespace {

class AutoAslLibrary
{
public:
  AutoAslLibrary()
    : mBase(OpenLibrary(reinterpret_cast<CONST_STRPTR>("asl.library"), 38))
  {}
  ~AutoAslLibrary() { if (mBase) CloseLibrary(mBase); }
  struct Library* get() const { return mBase; }

private:
  struct Library* mBase;
};

class AutoAslRequest
{
public:
  AutoAslRequest(struct Library* aBase, struct FileRequester* aReq)
    : mBase(aBase), mReq(aReq)
  {}
  ~AutoAslRequest()
  {
    if (mReq && mBase) {
      struct Library* aslBase = mBase;
      FreeAslRequest(mReq);
    }
  }
  struct FileRequester* get() const { return mReq; }

private:
  struct Library* mBase;
  struct FileRequester* mReq;
};

static bool
IsAmigaPatternMeta(char aCh)
{
  switch (aCh) {
    case '\'':
    case '#':
    case '?':
    case '(':
    case ')':
    case '|':
    case '~':
    case '[':
    case ']':
    case '%':
      return true;
    default:
      return false;
  }
}

static void
AppendEscapedAmigaLiteral(const nsACString& aText, nsACString& aOut)
{
  const char* p = aText.BeginReading();
  const char* end = aText.EndReading();
  for (; p < end; ++p) {
    if (IsAmigaPatternMeta(*p)) {
      aOut.Append('\'');
    }
    aOut.Append(*p);
  }
}

static void
AppendGlobAsAmigaPattern(const nsACString& aGlob, nsACString& aOut)
{
  const char* p = aGlob.BeginReading();
  const char* end = aGlob.EndReading();
  for (; p < end; ++p) {
    if (*p == '*') {
      aOut.AppendLiteral("#?");
    } else if (*p == '?') {
      aOut.Append('?');
    } else {
      if (IsAmigaPatternMeta(*p)) {
        aOut.Append('\'');
      }
      aOut.Append(*p);
    }
  }
}

// Convert a Gecko semicolon-separated glob filter (e.g. "*.html; *.htm") into
// an AmigaDOS pattern ("#?.(html|htm)"). Returns "#?" for catch-all filters.
static void
ConvertFilterToAmigaPattern(const nsCString& aFilter, nsACString& aOut)
{
  aOut.Truncate();
  if (aFilter.IsEmpty()) {
    aOut.AssignLiteral("#?");
    return;
  }

  nsTArray<nsCString> tokens;
  const char* start = aFilter.BeginReading();
  const char* end = aFilter.EndReading();
  while (start < end) {
    const char* semi = start;
    while (semi < end && *semi != ';') {
      ++semi;
    }
    nsAutoCString tok(Substring(start, semi));
    tok.CompressWhitespace(true, true);
    if (!tok.IsEmpty()) {
      if (tok.EqualsLiteral("*") || tok.EqualsLiteral("*.*") ||
          tok.EqualsLiteral("..apps")) {
        aOut.AssignLiteral("#?");
        return;
      }
      tokens.AppendElement(tok);
    }
    start = (semi < end) ? semi + 1 : end;
  }

  if (tokens.IsEmpty()) {
    aOut.AssignLiteral("#?");
    return;
  }

  // Prefer compact #?.(ext1|ext2) when every token is a simple "*.ext" glob.
  bool allSimpleExts = true;
  for (uint32_t i = 0; i < tokens.Length(); ++i) {
    const nsCString& t = tokens[i];
    if (t.Length() < 3 || t[0] != '*' || t[1] != '.' ||
        t.FindChar('*', 2) != kNotFound || t.FindChar('?', 2) != kNotFound) {
      allSimpleExts = false;
      break;
    }
  }

  if (allSimpleExts) {
    aOut.AppendLiteral("#?.");
    if (tokens.Length() == 1) {
      AppendEscapedAmigaLiteral(Substring(tokens[0], 2), aOut);
    } else {
      aOut.Append('(');
      for (uint32_t i = 0; i < tokens.Length(); ++i) {
        if (i > 0) {
          aOut.Append('|');
        }
        AppendEscapedAmigaLiteral(Substring(tokens[i], 2), aOut);
      }
      aOut.Append(')');
    }
    return;
  }

  if (tokens.Length() == 1) {
    AppendGlobAsAmigaPattern(tokens[0], aOut);
  } else {
    aOut.Append('(');
    for (uint32_t i = 0; i < tokens.Length(); ++i) {
      if (i > 0) {
        aOut.Append('|');
      }
      AppendGlobAsAmigaPattern(tokens[i], aOut);
    }
    aOut.Append(')');
  }
}

static void
JoinMorphOSPath(const nsACString& aDrawer, const nsACString& aLeaf,
                nsACString& aOut)
{
  if (aDrawer.IsEmpty()) {
    aOut = aLeaf;
    return;
  }
  aOut = aDrawer;
  if (aLeaf.IsEmpty()) {
    return;
  }
  char last = aDrawer.Last();
  if (last != ':' && last != '/') {
    aOut.Append('/');
  }
  aOut.Append(aLeaf);
}

static void
RememberDirectory(nsIFile** aSlot, nsIFile* aFile, bool aIsDir)
{
  if (!aFile) {
    return;
  }
  nsCOMPtr<nsIFile> dir;
  if (aIsDir) {
    aFile->Clone(getter_AddRefs(dir));
  } else {
    aFile->GetParent(getter_AddRefs(dir));
  }
  if (dir) {
    NS_IF_RELEASE(*aSlot);
    dir.forget(aSlot);
  }
}

} // anonymous namespace

NS_IMPL_ISUPPORTS(nsFilePicker, nsIFilePicker)

nsFilePicker::nsFilePicker()
  : mSelectedType(0)
{
}

nsFilePicker::~nsFilePicker()
{
}

void
nsFilePicker::Shutdown()
{
  NS_IF_RELEASE(sPrevDisplayDirectory);
}

void
nsFilePicker::InitNative(nsIWidget* aParent, const nsAString& aTitle)
{
  mParentWidget = aParent;
  mTitle.Assign(aTitle);
}

NS_IMETHODIMP
nsFilePicker::AppendFilter(const nsAString& aTitle, const nsAString& aFilter)
{
  nsAutoCString filter;
  CopyUTF16toUTF8(aFilter, filter);
  mFilters.AppendElement(filter);
  return NS_OK;
}

NS_IMETHODIMP
nsFilePicker::SetDefaultString(const nsAString& aString)
{
  mDefault = aString;
  return NS_OK;
}

NS_IMETHODIMP
nsFilePicker::GetDefaultString(nsAString& aString)
{
  // Per nsIFilePicker.idl.
  return NS_ERROR_FAILURE;
}

NS_IMETHODIMP
nsFilePicker::SetDefaultExtension(const nsAString& aExtension)
{
  mDefaultExtension = aExtension;
  return NS_OK;
}

NS_IMETHODIMP
nsFilePicker::GetDefaultExtension(nsAString& aExtension)
{
  aExtension = mDefaultExtension;
  return NS_OK;
}

NS_IMETHODIMP
nsFilePicker::GetFilterIndex(int32_t* aFilterIndex)
{
  NS_ENSURE_ARG_POINTER(aFilterIndex);
  *aFilterIndex = mSelectedType;
  return NS_OK;
}

NS_IMETHODIMP
nsFilePicker::SetFilterIndex(int32_t aFilterIndex)
{
  mSelectedType = aFilterIndex;
  return NS_OK;
}

NS_IMETHODIMP
nsFilePicker::GetFile(nsIFile** aFile)
{
  NS_ENSURE_ARG_POINTER(aFile);
  *aFile = nullptr;
  if (!mFile) {
    return NS_OK;
  }
  return mFile->Clone(aFile);
}

NS_IMETHODIMP
nsFilePicker::GetFileURL(nsIURI** aFileURL)
{
  NS_ENSURE_ARG_POINTER(aFileURL);
  *aFileURL = nullptr;
  if (!mFile) {
    return NS_OK;
  }
  return NS_NewFileURI(aFileURL, mFile);
}

NS_IMETHODIMP
nsFilePicker::GetFiles(nsISimpleEnumerator** aFiles)
{
  NS_ENSURE_ARG_POINTER(aFiles);
  if (mMode == modeOpenMultiple) {
    return NS_NewArrayEnumerator(aFiles, mFiles);
  }
  return nsBaseFilePicker::GetFiles(aFiles);
}

NS_IMETHODIMP
nsFilePicker::Show(int16_t* aReturn)
{
  NS_ENSURE_ARG_POINTER(aReturn);
  *aReturn = returnCancel;
  mFile = nullptr;
  mFiles.Clear();

  AutoAslLibrary library;
  struct Library* aslBase = library.get();
  if (!aslBase) {
    return NS_ERROR_NOT_AVAILABLE;
  }

  nsAutoCString sysTitle;
  if (!mTitle.IsEmpty()) {
    mozilla::widget::MorphOSMUI::ConvertUTF16ToSystemText(mTitle, sysTitle);
    sysTitle.ReplaceChar("\r\n", ' ');
  }

  nsAutoCString sysOkLabel;
  if (!mOkButtonLabel.IsEmpty()) {
    mozilla::widget::MorphOSMUI::ConvertUTF16ToSystemText(mOkButtonLabel,
                                                          sysOkLabel);
    sysOkLabel.ReplaceChar("\r\n", ' ');
  }

  nsAutoCString initialDrawer;
  if (mDisplayDirectory) {
    mDisplayDirectory->GetNativePath(initialDrawer);
  } else if (sPrevDisplayDirectory) {
    sPrevDisplayDirectory->GetNativePath(initialDrawer);
  }
  if (initialDrawer.IsEmpty()) {
    initialDrawer.AssignLiteral("RAM:");
  }

  nsAutoCString initialFile;
  if (mMode != modeGetFolder && !mDefault.IsEmpty()) {
    NS_CopyUnicodeToNative(mDefault, initialFile);
  }

  nsAutoCString sysPattern;
  if (mMode != modeGetFolder && !mFilters.IsEmpty()) {
    int32_t idx = mSelectedType;
    if (idx < 0 || static_cast<uint32_t>(idx) >= mFilters.Length()) {
      idx = 0;
    }
    nsAutoCString utf8Pattern;
    ConvertFilterToAmigaPattern(mFilters[idx], utf8Pattern);
    NS_MorphOSUTF8ToSystem(utf8Pattern, sysPattern);
  }

  struct Window* parentWin = nullptr;
  if (mParentWidget) {
    nsIWidget* top = mParentWidget->GetTopLevelWidget();
    nsIWidget* target = top ? top : mParentWidget.get();
    parentWin = static_cast<struct Window*>(
      target->GetNativeData(NS_NATIVE_WINDOW));
  }

  struct TagItem tags[16];
  uint32_t n = 0;
  // PrivateIDCMP prevents ASL from borrowing the parent window's shared
  // UserPort while nsAppShell owns it.
  tags[n++] = { ASLFR_PrivateIDCMP, TRUE };
  tags[n++] = { ASLFR_RejectIcons, TRUE };
  tags[n++] = { ASLFR_DoPatterns, TRUE };
  tags[n++] = { ASLFR_DoSaveMode,
                static_cast<IPTR>(mMode == modeSave ? TRUE : FALSE) };
  tags[n++] = { ASLFR_DrawersOnly,
                static_cast<IPTR>(mMode == modeGetFolder ? TRUE : FALSE) };
  tags[n++] = { ASLFR_DoMultiSelect,
                static_cast<IPTR>(mMode == modeOpenMultiple ? TRUE : FALSE) };
  tags[n++] = { ASLFR_InitialDrawer,
                reinterpret_cast<IPTR>(initialDrawer.get()) };

  if (parentWin) {
    tags[n++] = { ASLFR_Window, reinterpret_cast<IPTR>(parentWin) };
    tags[n++] = { ASLFR_SleepWindow, TRUE };
  }
  if (!sysTitle.IsEmpty()) {
    tags[n++] = { ASLFR_TitleText, reinterpret_cast<IPTR>(sysTitle.get()) };
  }
  if (!sysOkLabel.IsEmpty()) {
    tags[n++] = { ASLFR_PositiveText,
                  reinterpret_cast<IPTR>(sysOkLabel.get()) };
  }
  if (!initialFile.IsEmpty()) {
    tags[n++] = { ASLFR_InitialFile,
                  reinterpret_cast<IPTR>(initialFile.get()) };
  }
  if (!sysPattern.IsEmpty()) {
    tags[n++] = { ASLFR_InitialPattern,
                  reinterpret_cast<IPTR>(sysPattern.get()) };
  }
  tags[n++] = { TAG_DONE, 0 };

  AutoAslRequest reqGuard(
    aslBase,
    static_cast<struct FileRequester*>(AllocAslRequest(ASL_FileRequest, tags)));
  struct FileRequester* req = reqGuard.get();
  if (!req) {
    return NS_ERROR_OUT_OF_MEMORY;
  }

  if (!AslRequest(req, nullptr)) {
    return NS_OK;
  }

  nsAutoCString drawer;
  if (req->fr_Drawer) {
    drawer.Assign(reinterpret_cast<const char*>(req->fr_Drawer));
  }
  nsAutoCString file;
  if (req->fr_File) {
    file.Assign(reinterpret_cast<const char*>(req->fr_File));
  }

  if (mMode == modeGetFolder) {
    nsAutoCString folderPath;
    JoinMorphOSPath(drawer, file, folderPath);
    if (folderPath.IsEmpty()) {
      return NS_OK;
    }
    nsresult rv = NS_NewNativeLocalFile(folderPath, false,
                                        getter_AddRefs(mFile));
    if (NS_FAILED(rv)) {
      return rv;
    }
    RememberDirectory(&sPrevDisplayDirectory, mFile, true);
    *aReturn = returnOK;
    return NS_OK;
  }

  if (mMode == modeOpenMultiple) {
    if (req->fr_NumArgs > 0 && req->fr_ArgList) {
      for (LONG i = 0; i < req->fr_NumArgs; ++i) {
        const struct WBArg& arg = req->fr_ArgList[i];
        nsAutoCString argDrawer(drawer);
        if (arg.wa_Lock) {
          char lockBuf[1024];
          if (NameFromLock(arg.wa_Lock,
                           reinterpret_cast<STRPTR>(lockBuf),
                           sizeof(lockBuf))) {
            argDrawer.Assign(lockBuf);
          }
        }
        nsAutoCString leaf;
        if (arg.wa_Name) {
          leaf.Assign(reinterpret_cast<const char*>(arg.wa_Name));
        }
        nsAutoCString fullPath;
        JoinMorphOSPath(argDrawer, leaf, fullPath);
        if (fullPath.IsEmpty()) {
          continue;
        }
        nsCOMPtr<nsIFile> item;
        if (NS_SUCCEEDED(NS_NewNativeLocalFile(fullPath, false,
                                               getter_AddRefs(item)))) {
          mFiles.AppendObject(item);
        }
      }
    } else if (!file.IsEmpty()) {
      nsAutoCString fullPath;
      JoinMorphOSPath(drawer, file, fullPath);
      nsCOMPtr<nsIFile> item;
      if (NS_SUCCEEDED(NS_NewNativeLocalFile(fullPath, false,
                                             getter_AddRefs(item)))) {
        mFiles.AppendObject(item);
      }
    }

    if (mFiles.Count() == 0) {
      return NS_OK;
    }
    mFile = mFiles[0];
    RememberDirectory(&sPrevDisplayDirectory, mFile, false);
    *aReturn = returnOK;
    return NS_OK;
  }

  if (file.IsEmpty()) {
    return NS_OK;
  }

  nsAutoCString fullPath;
  JoinMorphOSPath(drawer, file, fullPath);
  if (fullPath.IsEmpty()) {
    return NS_OK;
  }

  nsresult rv = NS_NewNativeLocalFile(fullPath, false, getter_AddRefs(mFile));
  if (NS_FAILED(rv)) {
    return rv;
  }

  RememberDirectory(&sPrevDisplayDirectory, mFile, false);

  if (mMode == modeSave) {
    bool exists = false;
    if (NS_SUCCEEDED(mFile->Exists(&exists)) && exists) {
      *aReturn = returnReplace;
      return NS_OK;
    }
  }

  *aReturn = returnOK;
  return NS_OK;
}
