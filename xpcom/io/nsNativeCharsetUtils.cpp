/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "xpcom-private.h"

//-----------------------------------------------------------------------------
// Windows
//-----------------------------------------------------------------------------
#if defined(XP_WIN)

#include <windows.h>
#include "nsString.h"
#include "nsAString.h"
#include "nsReadableUtils.h"

using namespace mozilla;

nsresult
NS_CopyNativeToUnicode(const nsACString& aInput, nsAString& aOutput)
{
  uint32_t inputLen = aInput.Length();

  nsACString::const_iterator iter;
  aInput.BeginReading(iter);

  const char* buf = iter.get();

  // determine length of result
  uint32_t resultLen = 0;
  int n = ::MultiByteToWideChar(CP_ACP, 0, buf, inputLen, nullptr, 0);
  if (n > 0) {
    resultLen += n;
  }

  // allocate sufficient space
  if (!aOutput.SetLength(resultLen, fallible)) {
    return NS_ERROR_OUT_OF_MEMORY;
  }
  if (resultLen > 0) {
    nsAString::iterator out_iter;
    aOutput.BeginWriting(out_iter);

    char16_t* result = out_iter.get();

    ::MultiByteToWideChar(CP_ACP, 0, buf, inputLen, wwc(result), resultLen);
  }
  return NS_OK;
}

nsresult
NS_CopyUnicodeToNative(const nsAString&  aInput, nsACString& aOutput)
{
  uint32_t inputLen = aInput.Length();

  nsAString::const_iterator iter;
  aInput.BeginReading(iter);

  char16ptr_t buf = iter.get();

  // determine length of result
  uint32_t resultLen = 0;

  int n = ::WideCharToMultiByte(CP_ACP, 0, buf, inputLen, nullptr, 0,
                                nullptr, nullptr);
  if (n > 0) {
    resultLen += n;
  }

  // allocate sufficient space
  if (!aOutput.SetLength(resultLen, fallible)) {
    return NS_ERROR_OUT_OF_MEMORY;
  }
  if (resultLen > 0) {
    nsACString::iterator out_iter;
    aOutput.BeginWriting(out_iter);

    // default "defaultChar" is '?', which is an illegal character on windows
    // file system.  That will cause file uncreatable. Change it to '_'
    const char defaultChar = '_';

    char* result = out_iter.get();

    ::WideCharToMultiByte(CP_ACP, 0, buf, inputLen, result, resultLen,
                          &defaultChar, nullptr);
  }
  return NS_OK;
}

// moved from widget/windows/nsToolkit.cpp
int32_t
NS_ConvertAtoW(const char* aStrInA, int aBufferSize, char16_t* aStrOutW)
{
  return MultiByteToWideChar(CP_ACP, 0, aStrInA, -1, wwc(aStrOutW), aBufferSize);
}

int32_t
NS_ConvertWtoA(const char16_t* aStrInW, int aBufferSizeOut,
               char* aStrOutA, const char* aDefault)
{
  if ((!aStrInW) || (!aStrOutA) || (aBufferSizeOut <= 0)) {
    return 0;
  }

  int numCharsConverted = WideCharToMultiByte(CP_ACP, 0, char16ptr_t(aStrInW), -1,
                                              aStrOutA, aBufferSizeOut,
                                              aDefault, nullptr);

  if (!numCharsConverted) {
    if (GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
      // Overflow, add missing null termination but return 0
      aStrOutA[aBufferSizeOut - 1] = '\0';
    } else {
      // Other error, clear string and return 0
      aStrOutA[0] = '\0';
    }
  } else if (numCharsConverted < aBufferSizeOut) {
    // Add 2nd null (really necessary?)
    aStrOutA[numCharsConverted] = '\0';
  }

  return numCharsConverted;
}

#elif defined(XP_MORPHOS)

//-----------------------------------------------------------------------------
// MorphOS: the native charset is the system charset (charsets.library).
//
// Unicode -> native: the system charset when every character is
// representable, else the UTF-8 bytes (unique names, no '?' collisions).
// Native -> Unicode: UTF-8 when the bytes are valid UTF-8 (names written by
// 57.2, which used UTF-8), else the system charset.  Rare ambiguity: a
// system-charset name whose bytes also form valid UTF-8 (Latin-2 "\xC3\xB3",
// i.e. two letters) decodes as UTF-8.  Pure ASCII never opens the library.
//-----------------------------------------------------------------------------

#include "mozilla/Atomics.h"
#include "nsString.h"
#include "nsReadableUtils.h"

#include <libraries/charsets.h>
#include <proto/exec.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Own library base, opened once lazily and cached for the process lifetime.
// This file is unified with others: keep only ConvertTagList from the inline
// header (its GetLength macro breaks nsIStorageStream and friends).
#define CHARSETS_BASE_NAME charsetsBase
#include <ppcinline/charsets.h>
#undef GetSystemCharset
#undef GetUTF16BE
#undef GetUTF16LE
#undef GetByteSize
#undef GetCharsetName
#undef GetLength
#undef GetCharsetNumber
#undef ConvertTags

static mozilla::Atomic<struct Library*> sCharsetsBase(nullptr);

static void
CloseCharsetsLibrary()
{
  if (struct Library* base = sCharsetsBase.exchange(nullptr)) {
    CloseLibrary(base);
  }
}

// Converts aInput between IANA encodings.  Returns how many '?' the
// conversion added (unrepresentable characters), or -1 when charsets.library
// or the encoding is unavailable (aOutput is then unchanged).
static int32_t
ConvertCharset(const nsACString& aInput, ULONG aFromMib, ULONG aToMib,
               nsACString& aOutput)
{
  struct Library* charsetsBase = sCharsetsBase;
  if (!charsetsBase) {
    struct Library* opened = OpenLibrary((CONST_STRPTR)"charsets.library", 52);
    if (!opened) {
      return -1;
    }
    if (!sCharsetsBase.compareExchange(nullptr, opened)) {
      CloseLibrary(opened);
      charsetsBase = sCharsetsBase;
    } else {
      atexit(CloseCharsetsLibrary);
      charsetsBase = opened;
    }
  }
  int32_t added = -1;
  LONG bytes = 0;
  struct TagItem size[] = { { CST_GetUnterminatedBytes, (ULONG)&bytes },
                            { TAG_DONE, 0 } };
  nsAutoCString out;
  // +4: room for the terminator of any encoding.
  if (ConvertTagList((APTR)aInput.BeginReading(), aInput.Length(), nullptr, -1,
                     aFromMib, aToMib, size) >= 0 && bytes >= 0 &&
      out.SetLength(bytes + 4, mozilla::fallible) &&
      ConvertTagList((APTR)aInput.BeginReading(), aInput.Length(), out.BeginWriting(),
                     bytes + 4, aFromMib, aToMib, nullptr) >= 0) {
    out.SetLength(bytes);
    added = int32_t(out.CountChar('?')) - int32_t(aInput.CountChar('?'));
    if (added < 0) {
      added = 0;
    }
    aOutput = out;
  }
  return added;
}

bool
NS_MorphOSUTF8ToSystem(const nsACString& aUTF8, nsACString& aSystem)
{
  aSystem = aUTF8;
  if (IsASCII(aUTF8)) {
    return true;
  }
  return ConvertCharset(aUTF8, MIBENUM_UTF_8, MIBENUM_SYSTEM, aSystem) == 0;
}

bool
NS_MorphOSSystemToUTF8(const nsACString& aSystem, nsACString& aUTF8)
{
  if (IsASCII(aSystem)) {
    aUTF8 = aSystem;
    return true;
  }
  return ConvertCharset(aSystem, MIBENUM_SYSTEM, MIBENUM_UTF_8, aUTF8) == 0;
}

nsresult
NS_CopyNativeToUnicode(const nsACString& aInput, nsAString& aOutput)
{
  if (IsASCII(aInput) || IsUTF8(aInput, false)) {
    CopyUTF8toUTF16(aInput, aOutput);
    return NS_OK;
  }
  nsAutoCString utf8(aInput);
  ConvertCharset(aInput, MIBENUM_SYSTEM, MIBENUM_UTF_8, utf8);
  CopyUTF8toUTF16(utf8, aOutput);
  return NS_OK;
}

nsresult
NS_CopyUnicodeToNative(const nsAString& aInput, nsACString& aOutput)
{
  NS_ConvertUTF16toUTF8 utf8(aInput);
  nsAutoCString system;
  aOutput = NS_MorphOSUTF8ToSystem(utf8, system) ? system : utf8;
  return NS_OK;
}

// OS.File reaches libc through js-ctypes, which passes paths as UTF-8.  The
// dlsym table in mfbt/MorphOSCompat.c sends those paths and readdir names
// through these two, so OS.File (downloads' .part rename, writeAtomic, ...)
// gets the nsLocalFile rule.  nsLocalFile calls libc directly, so nothing is
// converted twice.

// Returns a malloc'd native path, or nullptr when aUTF8 is used as is (ASCII,
// not exactly representable, or only the 57.2 UTF-8 name exists, as in
// nsLocalFile::InitWithPath).
extern "C" char*
NS_MorphOSCtypesPathToNative(const char* aUTF8)
{
  nsDependentCString utf8(aUTF8);
  nsAutoCString native;
  if (IsASCII(utf8) || !NS_MorphOSUTF8ToSystem(utf8, native) ||
      (access(native.get(), F_OK) != 0 && access(aUTF8, F_OK) == 0)) {
    return nullptr;
  }
  char* out = (char*)malloc(native.Length() + 1);
  if (out) {
    memcpy(out, native.get(), native.Length() + 1);
  }
  return out;
}

// Rewrites a native name in place as UTF-8 (NS_CopyNativeToUnicode rule);
// left alone when it is already UTF-8 or the result does not fit.
extern "C" void
NS_MorphOSCtypesNameToUTF8(char* aName, size_t aSize)
{
  nsDependentCString name(aName);
  nsAutoCString utf8;
  if (!IsASCII(name) && !IsUTF8(name, false) &&
      ConvertCharset(name, MIBENUM_SYSTEM, MIBENUM_UTF_8, utf8) >= 0 &&
      utf8.Length() < aSize) {
    memcpy(aName, utf8.get(), utf8.Length() + 1);
  }
}

#undef ConvertTagList
#undef CHARSETS_BASE_NAME

#else

// Non-windows will always use UTF-8 conversion.

#include "nsReadableUtils.h"

nsresult
NS_CopyNativeToUnicode(const nsACString& aInput, nsAString& aOutput)
{
  CopyUTF8toUTF16(aInput, aOutput);
  return NS_OK;
}

nsresult
NS_CopyUnicodeToNative(const nsAString& aInput, nsACString& aOutput)
{
  CopyUTF16toUTF8(aInput, aOutput);
  return NS_OK;
}

#endif
