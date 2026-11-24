/* -*- Mode: C++; tab-width: 20; indent-tabs-mode: nil; c-basic-offset: 4 -*-
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * The MorphOS backend is deliberately small for now: the drawing side is
 * software cairo (via the system cairo.library) and there is no font
 * backend yet, so the only overrides are the two pure virtuals plus the
 * font-list factory (which the empty gfxMorphOSFontList in the .cpp
 * satisfies so that gfxPlatformFontList::Init() does not abort startup).
 * Acceleration hooks are answered negatively by the base class.
 */

#ifndef GFX_PLATFORM_MORPHOS_H
#define GFX_PLATFORM_MORPHOS_H

#include "gfxPlatform.h"

class gfxPlatformMorphOS : public gfxPlatform {
public:
  gfxPlatformMorphOS();
  virtual ~gfxPlatformMorphOS();

  static gfxPlatformMorphOS* GetPlatform() {
    return (gfxPlatformMorphOS*)gfxPlatform::GetPlatform();
  }

  virtual already_AddRefed<gfxASurface>
  CreateOffscreenSurface(const IntSize& aSize,
                         gfxImageFormat aFormat) override;

  virtual gfxPlatformFontList* CreatePlatformFontList() override;

  gfxFontGroup* CreateFontGroup(const mozilla::FontFamilyList& aFontFamilyList,
                                const gfxFontStyle* aStyle,
                                gfxTextPerfMetrics* aTextPerf,
                                gfxUserFontSet* aUserFontSet,
                                gfxFloat aDevToCssSize) override;

  /* The base class answers false, which rejects every src:url() @font-face
   * before FontFaceLoader ever creates a channel (no request reaches the
   * server and the face ends up in the "error" state).  The MorphOS backend
   * builds user fonts with FreeType, so the common formats are supported. */
  virtual bool IsFontFormatSupported(nsIURI* aFontURI,
                                     uint32_t aFormatFlags) override;
};

#endif /* GFX_PLATFORM_MORPHOS_H */
