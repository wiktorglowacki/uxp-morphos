/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsClipboard.h"

#include "imgIContainer.h"
#include "imgIEncoder.h"
#include "mozilla/gfx/2D.h"
#include "mozilla/RefPtr.h"
#include "mozilla/UniquePtr.h"
#include "mozilla/UniquePtrExtensions.h"
#include "nsArrayUtils.h"
#include "nsComponentManagerUtils.h"
#include "nsIClipboardOwner.h"
#include "nsIInputStream.h"
#include "nsISupportsPrimitives.h"
#include "nsPrimitiveHelpers.h"
#include "nsReadableUtils.h"
#include "nsString.h"

#include <limits.h>
#include <stdint.h>
#include <string.h>

#include <libraries/charsets.h>
#include <libraries/clipboard.h>
#include <proto/exec.h>

// Avoid libauto's global library base; every operation owns its open/close.
#define CLIPBOARD_BASE_NAME clipboardBase
#include <ppcinline/clipboard.h>

using mozilla::MakeUniqueFallible;
using mozilla::UniquePtr;
using mozilla::gfx::DataSourceSurface;
using mozilla::gfx::IntSize;
using mozilla::gfx::SourceSurface;
using mozilla::gfx::SurfaceFormat;

NS_IMPL_ISUPPORTS_INHERITED0(nsClipboard, nsBaseClipboard)

// Cap clipboard image buffers at 256 MiB to guard against corrupt clips.
static const size_t kMaxClipImageBytes = 256u * 1024u * 1024u;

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
IsImageFlavor(const char* aFlavor)
{
  return aFlavor && (!strcmp(aFlavor, kPNGImageMime) ||
                     !strcmp(aFlavor, kJPEGImageMime) ||
                     !strcmp(aFlavor, kJPGImageMime));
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

static bool
TransferImage(nsITransferable* aTransferable, imgIContainer** aImage)
{
  *aImage = nullptr;
  nsCOMPtr<nsISupports> data;
  uint32_t length = 0;
  if (NS_FAILED(aTransferable->GetTransferData(kNativeImageMime,
                                               getter_AddRefs(data),
                                               &length)) || !data) {
    return false;
  }
  nsCOMPtr<nsISupportsInterfacePointer> ptr = do_QueryInterface(data);
  if (!ptr) {
    return false;
  }
  nsCOMPtr<nsISupports> raw;
  if (NS_FAILED(ptr->GetData(getter_AddRefs(raw))) || !raw) {
    return false;
  }
  nsCOMPtr<imgIContainer> image = do_QueryInterface(raw);
  if (!image) {
    return false;
  }
  image.forget(aImage);
  return true;
}

static inline uint8_t
UnpremultiplyChannel(uint8_t aColor, uint8_t aAlpha)
{
  uint32_t v = (uint32_t(aColor) * 255u + uint32_t(aAlpha) / 2u) / aAlpha;
  return static_cast<uint8_t>(v > 255u ? 255u : v);
}

// Convert Gecko's premultiplied host-word ARGB surface to clipboard.library's
// straight-alpha big-endian ARGB32 (0xAARRGGBB / memory [A,R,G,B]).
static bool
WriteImage(struct Library* clipboardBase, imgIContainer* aImage)
{
  if (clipboardBase->lib_Version < 53) {
    return false;
  }

  RefPtr<SourceSurface> surface =
    aImage->GetFrame(imgIContainer::FRAME_CURRENT,
                     imgIContainer::FLAG_SYNC_DECODE);
  if (!surface) {
    surface = aImage->GetFrame(imgIContainer::FRAME_CURRENT,
                               imgIContainer::FLAG_NONE);
  }
  if (!surface) {
    return false;
  }

  RefPtr<DataSourceSurface> dataSurface = surface->GetDataSurface();
  if (!dataSurface) {
    return false;
  }

  IntSize size = dataSurface->GetSize();
  if (size.width <= 0 || size.height <= 0 ||
      uint64_t(size.width) * uint64_t(size.height) > kMaxClipImageBytes / 4) {
    return false;
  }

  DataSourceSurface::MappedSurface map;
  if (!dataSurface->Map(DataSourceSurface::MapType::READ, &map)) {
    return false;
  }

  const SurfaceFormat format = dataSurface->GetFormat();
  const uint32_t width = static_cast<uint32_t>(size.width);
  const uint32_t height = static_cast<uint32_t>(size.height);
  if (!map.mData || map.mStride < 0 || uint32_t(map.mStride) < width * 4u) {
    dataSurface->Unmap();
    return false;
  }
  UniquePtr<uint32_t[]> argb =
    MakeUniqueFallible<uint32_t[]>(size_t(width) * size_t(height));
  if (!argb) {
    dataSurface->Unmap();
    return false;
  }

  bool ok = true;
  for (uint32_t y = 0; y < height && ok; ++y) {
    const uint8_t* srcRow = map.mData + size_t(y) * size_t(map.mStride);
    uint32_t* dstRow = argb.get() + size_t(y) * size_t(width);
    switch (format) {
      // On big-endian MorphOS, SurfaceFormat::B8G8R8A8 aliases
      // A8R8G8B8_UINT32 (host uint32_t 0xAARRGGBB, premultiplied).
      case SurfaceFormat::B8G8R8A8:
      case SurfaceFormat::A8R8G8B8: {
        const uint32_t* src = reinterpret_cast<const uint32_t*>(srcRow);
        for (uint32_t x = 0; x < width; ++x) {
          uint32_t px = src[x];
          uint8_t a = (px >> 24) & 0xFF;
          if (a == 0) {
            dstRow[x] = 0;
          } else if (a == 0xFF) {
            dstRow[x] = px;
          } else {
            uint8_t r = UnpremultiplyChannel((px >> 16) & 0xFF, a);
            uint8_t g = UnpremultiplyChannel((px >> 8) & 0xFF, a);
            uint8_t b = UnpremultiplyChannel(px & 0xFF, a);
            dstRow[x] = (uint32_t(a) << 24) | (uint32_t(r) << 16) |
                        (uint32_t(g) << 8) | uint32_t(b);
          }
        }
        break;
      }
      case SurfaceFormat::B8G8R8X8:
      case SurfaceFormat::X8R8G8B8: {
        const uint32_t* src = reinterpret_cast<const uint32_t*>(srcRow);
        for (uint32_t x = 0; x < width; ++x) {
          dstRow[x] = 0xFF000000u | (src[x] & 0x00FFFFFFu);
        }
        break;
      }
      case SurfaceFormat::R8G8B8A8: {
        for (uint32_t x = 0; x < width; ++x) {
          const uint8_t* p = srcRow + size_t(x) * 4;
          uint8_t a = p[3];
          if (a == 0) {
            dstRow[x] = 0;
          } else if (a == 0xFF) {
            dstRow[x] = (0xFFu << 24) | (uint32_t(p[0]) << 16) |
                        (uint32_t(p[1]) << 8) | uint32_t(p[2]);
          } else {
            uint8_t r = UnpremultiplyChannel(p[0], a);
            uint8_t g = UnpremultiplyChannel(p[1], a);
            uint8_t b = UnpremultiplyChannel(p[2], a);
            dstRow[x] = (uint32_t(a) << 24) | (uint32_t(r) << 16) |
                        (uint32_t(g) << 8) | uint32_t(b);
          }
        }
        break;
      }
      case SurfaceFormat::R8G8B8X8: {
        for (uint32_t x = 0; x < width; ++x) {
          const uint8_t* p = srcRow + size_t(x) * 4;
          dstRow[x] = 0xFF000000u | (uint32_t(p[0]) << 16) |
                      (uint32_t(p[1]) << 8) | uint32_t(p[2]);
        }
        break;
      }
      default:
        ok = false;
        break;
    }
  }

  dataSurface->Unmap();
  if (!ok) {
    return false;
  }

  struct TagItem tags[] = {
    { CLP_Width, static_cast<IPTR>(width) },
    { CLP_Height, static_cast<IPTR>(height) },
    { CLP_Format, CLIPPIXFMT_ARGB32 },
    { CLP_Data, reinterpret_cast<IPTR>(argb.get()) },
    { TAG_DONE, 0 }
  };
  return WriteClipImageA(tags) == 0;
}

static nsresult
ReadImageStream(struct Library* clipboardBase, const nsACString& aFlavor,
                nsIInputStream** aStream)
{
  *aStream = nullptr;

  if (clipboardBase->lib_Version < 53) {
    return NS_ERROR_NOT_AVAILABLE;
  }

  // Query dimensions and required buffer size first, then read into our own
  // buffer via CLP_Data so ownership stays with Gecko.
  LONG width = 0;
  LONG height = 0;
  LONG size = 0;
  LONG error = 0;
  struct TagItem queryTags[] = {
    { CLP_Width, reinterpret_cast<IPTR>(&width) },
    { CLP_Height, reinterpret_cast<IPTR>(&height) },
    { CLP_Size, reinterpret_cast<IPTR>(&size) },
    { CLP_ReadError, reinterpret_cast<IPTR>(&error) },
    { TAG_DONE, 0 }
  };
  (void)ReadClipImageA(queryTags);
  if (error || width <= 0 || height <= 0 || size <= 0 ||
      uint64_t(size) > kMaxClipImageBytes ||
      uint64_t(width) * uint64_t(height) * 4u > uint64_t(size)) {
    return NS_ERROR_FAILURE;
  }

  UniquePtr<uint8_t[]> pixels =
    MakeUniqueFallible<uint8_t[]>(static_cast<size_t>(size));
  if (!pixels) {
    return NS_ERROR_OUT_OF_MEMORY;
  }

  LONG width2 = 0;
  LONG height2 = 0;
  LONG size2 = size;
  LONG error2 = 0;
  struct TagItem readTags[] = {
    { CLP_Width, reinterpret_cast<IPTR>(&width2) },
    { CLP_Height, reinterpret_cast<IPTR>(&height2) },
    { CLP_Size, reinterpret_cast<IPTR>(&size2) },
    { CLP_Data, reinterpret_cast<IPTR>(pixels.get()) },
    { CLP_ReadError, reinterpret_cast<IPTR>(&error2) },
    { TAG_DONE, 0 }
  };
  APTR got = ReadClipImageA(readTags);
  if (got != pixels.get() || error2 || width2 <= 0 || height2 <= 0 ||
      size2 <= 0 || uint64_t(size2) > uint64_t(size) ||
      uint64_t(width2) * uint64_t(height2) * 4u > uint64_t(size2)) {
    return NS_ERROR_FAILURE;
  }

  // ReadClipImageA outputs straight-alpha ARGB32 ([A,R,G,B] on big-endian PPC);
  // rotate in place to straight-alpha RGBA for imgIEncoder::INPUT_FORMAT_RGBA.
  const size_t pixelCount = size_t(width2) * size_t(height2);
  uint8_t* p = pixels.get();
  for (size_t i = 0; i < pixelCount; ++i, p += 4) {
    uint8_t a = p[0];
    p[0] = p[1];
    p[1] = p[2];
    p[2] = p[3];
    p[3] = a;
  }

  const char* contract = aFlavor.EqualsLiteral(kPNGImageMime)
    ? "@mozilla.org/image/encoder;2?type=image/png"
    : "@mozilla.org/image/encoder;2?type=image/jpeg";
  nsCOMPtr<imgIEncoder> encoder = do_CreateInstance(contract);
  if (!encoder) {
    return NS_ERROR_FAILURE;
  }

  const uint32_t stride = static_cast<uint32_t>(width2) * 4u;
  nsresult rv = encoder->InitFromData(pixels.get(),
                                      stride * static_cast<uint32_t>(height2),
                                      static_cast<uint32_t>(width2),
                                      static_cast<uint32_t>(height2),
                                      stride,
                                      imgIEncoder::INPUT_FORMAT_RGBA,
                                      EmptyString());
  if (NS_FAILED(rv)) {
    return rv;
  }

  nsCOMPtr<nsIInputStream> stream = do_QueryInterface(encoder);
  if (!stream) {
    return NS_ERROR_FAILURE;
  }
  stream.forget(aStream);
  return NS_OK;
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

  // "Copy Image" populates kNativeImageMime alongside fallback URL/HTML text;
  // prefer the image clip since clipboard unit 0 holds a single type.
  bool imageUnsupportedV52 = false;
  nsCOMPtr<imgIContainer> image;
  if (TransferImage(transferable, getter_AddRefs(image))) {
    AutoClipboardLibrary library;
    struct Library* clipboardBase = library.get();
    if (!clipboardBase) {
      return NS_ERROR_NOT_AVAILABLE;
    }
    if (clipboardBase->lib_Version < 53) {
      imageUnsupportedV52 = true;
    } else if (WriteImage(clipboardBase, image)) {
      return NS_OK;
    }
  }

  nsAutoCString plain;
  if (!TransferText(transferable, kUnicodeMime, plain) &&
      !TransferText(transferable, kTextMime, plain)) {
    return imageUnsupportedV52 ? NS_ERROR_NOT_AVAILABLE : NS_ERROR_FAILURE;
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
  const LONG clipType = GetClipType(0);
  uint32_t count = 0;
  flavors->GetLength(&count);
  for (uint32_t i = 0; i < count; ++i) {
    nsCOMPtr<nsISupportsCString> flavor = do_QueryElementAt(flavors, i);
    nsAutoCString name;
    if (!flavor || NS_FAILED(flavor->GetData(name))) {
      continue;
    }
    if (IsImageFlavor(name.get())) {
      if (clipType != CLIPTYPE_IMAGE) {
        continue;
      }
      nsCOMPtr<nsIInputStream> stream;
      rv = ReadImageStream(clipboardBase, name, getter_AddRefs(stream));
      if (NS_SUCCEEDED(rv) && stream) {
        return aTransferable->SetTransferData(name.get(), stream,
                                              sizeof(nsIInputStream*));
      }
      if (rv == NS_ERROR_OUT_OF_MEMORY) {
        return rv;
      }
      continue;
    }
    if (clipType != CLIPTYPE_TEXT) {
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
  const LONG clipType = GetClipType(0);
  if (clipType == CLIPTYPE_IMAGE) {
    if (clipboardBase->lib_Version < 53) {
      return NS_OK;
    }
    for (uint32_t i = 0; i < aLength; ++i) {
      if (IsImageFlavor(aFlavorList[i])) {
        *aResult = true;
        break;
      }
    }
    return NS_OK;
  }
  if (clipType != CLIPTYPE_TEXT) {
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
