/* -*- Mode: C++; tab-width: 20; indent-tabs-mode: nil; c-basic-offset: 4 -*-
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "gfxPlatformMorphOS.h"

#include <stdlib.h>

#include "gfxImageSurface.h"
#include "gfxFont.h"
#include "gfxMorphOSFontList.h"
#include "gfxPlatformFontList.h"
#include "gfxTextRun.h"
#include "gfxUserFontSet.h"
#include "mozilla/gfx/2D.h"
#include "mozilla/MorphOSCompat.h"
#include "mozilla/Preferences.h"

using namespace mozilla;
using namespace mozilla::gfx;

gfxPlatformMorphOS::gfxPlatformMorphOS()
{
}

gfxPlatformMorphOS::~gfxPlatformMorphOS()
{
}

bool
gfxPlatform::MorphOSGPUAccelerationEnabled()
{
  /* Read once, at the first window: the preference checkbox says a restart
   * applies a change, and the layer workarounds must not disagree with the
   * window target within a session.  The pref default here is the one all.js
   * ships, so a profile that predates the pref still gets the same answer. */
  static const bool sEnabled = [] {
    const bool pref = Preferences::GetBool("morphos.gpu.acceleration", true);
    return MorphOSGPULaneRequested(pref, getenv("MOZ_MORPHOS_SKIA_GPU")) != 0;
  }();
  return sEnabled;
}

already_AddRefed<gfxASurface>
gfxPlatformMorphOS::CreateOffscreenSurface(const IntSize& aSize,
                                           gfxImageFormat aFormat)
{
  if (!Factory::AllowedSurfaceSize(aSize)) {
    return nullptr;
  }

  /* No window-system or accelerated surfaces: every offscreen target is a
   * plain software image surface.  (The gfxImageSurface constructor zeroes
   * the pixels, so no separate clear is needed.) */
  RefPtr<gfxASurface> newSurface = new gfxImageSurface(aSize, aFormat);
  if (newSurface->CairoStatus()) {
    newSurface = nullptr;
  }
  return newSurface.forget();
}

gfxPlatformFontList*
gfxPlatformMorphOS::CreatePlatformFontList()
{
  MorphOSTrace("gfx-platform: create platform font list");
  gfxPlatformFontList* list = new gfxMorphOSFontList();
  if (NS_SUCCEEDED(list->InitFontList())) {
    return list;
  }
  gfxPlatformFontList::Shutdown();
  return nullptr;
}

gfxFontGroup*
gfxPlatformMorphOS::CreateFontGroup(const FontFamilyList& aFontFamilyList,
                                    const gfxFontStyle* aStyle,
                                    gfxTextPerfMetrics* aTextPerf,
                                    gfxUserFontSet* aUserFontSet,
                                    gfxFloat aDevToCssSize)
{
  return new gfxFontGroup(aFontFamilyList, aStyle, aTextPerf, aUserFontSet,
                          aDevToCssSize);
}

bool
gfxPlatformMorphOS::IsFontFormatSupported(nsIURI* aFontURI,
                                          uint32_t aFormatFlags)
{
  // gfxPlatform's default answers false for everything, so gfxUserFontEntry
  // never starts a load and marks the format unsupported.
  NS_ASSERTION(!(aFormatFlags & gfxUserFontSet::FLAG_FORMAT_NOT_USED),
               "strange font format hint set");

  // WOFF, WOFF2 and plain SFNT (TrueType/OpenType) all end up in
  // FT_New_Memory_Face after gfxUserFontSet has decompressed them.
  if (aFormatFlags & gfxUserFontSet::FLAG_FORMATS_COMMON) {
    return true;
  }

  // reject all other formats, known and unknown
  if (aFormatFlags != 0) {
    return false;
  }

  // no format hint set, need to look at data
  return true;
}
