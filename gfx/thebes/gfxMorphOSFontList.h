/* -*- Mode: C++; tab-width: 20; indent-tabs-mode: nil; c-basic-offset: 4 -*-
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_MORPHOSFONTLIST_H
#define GFX_MORPHOSFONTLIST_H

#include "mozilla/MemoryReporting.h"
#include "gfxFT2FontBase.h"
#include "gfxPlatformFontList.h"

// FreeType types are only forward-declared here (same trick as
// gfxFT2Utils.h), so that this header can be included without pulling in
// <ft2build.h>/FT_FREETYPE_H and the FreeType include path.
typedef struct FT_FaceRec_* FT_Face;
typedef struct FT_LibraryRec_* FT_Library;

/*
 * MorphOSFontEntry: a gfxFontEntry for a single face FreeType can render.
 * Modelled on the Android FT2FontEntry (gfxFT2FontList.{h,cpp}), without the
 * omnijar / IPC / startup-cache machinery: an entry for an installed font
 * remembers only its file name and face index and instantiates the FT_Face
 * and cairo_font_face_t on first use.
 */
class MorphOSFontEntry final : public gfxFontEntry
{
public:
    explicit MorphOSFontEntry(const nsAString& aFaceName) :
        gfxFontEntry(aFaceName),
        mFTFace(nullptr),
        mFontFace(nullptr),
        mFTFontIndex(0)
    {
    }

    ~MorphOSFontEntry();

    const nsString& GetName() const { return Name(); }

    // Create a font entry for a downloaded font (@font-face data).
    // Ownership of aFontData is passed in here and the data is free()'d
    // even on failure.
    static MorphOSFontEntry*
    CreateFontEntry(const nsAString& aFontName,
                    uint16_t aWeight,
                    int16_t aStretch,
                    uint8_t aStyle,
                    const uint8_t* aFontData,
                    uint32_t aLength);

    // Create a font entry for an FT_Face read from an installed font.
    // aFontData (if non-nullptr) is malloc'ed data that aFace depends on;
    // it is freed together with the face by the FTUserFontData owned by the
    // cairo font face.  Installed fonts do not keep their FT_Face alive.
    static MorphOSFontEntry*
    CreateFontEntry(FT_Face aFace,
                    const char* aFilename, uint8_t aIndex,
                    const nsAString& aName,
                    const uint8_t* aFontData = nullptr);

    virtual gfxFont* CreateFontInstance(const gfxFontStyle* aFontStyle,
                                        bool aNeedsBold) override;

    // Create (if necessary) and return the cairo_font_face for this font.
    // This may fail and return null, so callers must handle that.
    cairo_font_face_t* CairoFontFace();

    // Create a cairo_scaled_font for this face with the given style;
    // synthetic oblique is handled by skewing the cairo font matrix.
    cairo_scaled_font_t* CreateScaledFont(const gfxFontStyle* aStyle);

    virtual nsresult ReadCMAP(FontInfoData* aFontInfoData = nullptr) override;

    virtual hb_blob_t* GetFontTable(uint32_t aTableTag) override;

    virtual nsresult CopyFontTable(uint32_t aTableTag,
                                   nsTArray<uint8_t>& aBuffer) override;

    virtual void AddSizeOfExcludingThis(mozilla::MallocSizeOf aMallocSizeOf,
                                        FontListSizes* aSizes) const override;
    virtual void AddSizeOfIncludingThis(mozilla::MallocSizeOf aMallocSizeOf,
                                        FontListSizes* aSizes) const override;

    FT_Face mFTFace;
    cairo_font_face_t* mFontFace;

    nsCString mFilename;
    uint8_t mFTFontIndex;
};

/*
 * gfxMorphOSFont: the gfxFont instance for a MorphOSFontEntry.  Subclasses
 * gfxFT2FontBase the same way GTK's gfxFontconfigFont does, and deliberately
 * does not override ShapeText(), so the generic shaper chain (HarfBuzz /
 * Graphite, gfxFont::ShapeText) is used instead of the Android FT-kerning
 * fallback in gfxFT2Fonts.cpp (which is Android-only and not built here).
 */
class gfxMorphOSFont final : public gfxFT2FontBase
{
public:
    gfxMorphOSFont(cairo_scaled_font_t* aScaledFont,
                   gfxFontEntry* aFontEntry,
                   const gfxFontStyle* aFontStyle,
                   bool aNeedsBold);

    virtual already_AddRefed<mozilla::gfx::ScaledFont>
    GetScaledFont(DrawTarget* aTarget) override;

private:
    virtual ~gfxMorphOSFont();
};

// The StartupCache-backed per-file font list cache, defined in the .cpp.
class FontNameCache;

/*
 * gfxMorphOSFontList: the MorphOS gfxPlatformFontList.
 *
 * InitFontListForPlatform() scans MOSSYS:Fonts/_ttf and SYS:Fonts/_ttf (the
 * directories OWB's fonts.conf used) with libnix opendir()/readdir(), and
 * reads each .ttf/.ttc/.otf with FreeType; family/face names come from
 * FT_Face::family_name / style_name.  The result per file is kept in the
 * StartupCache (FontNameCache, same scheme as Android's gfxFT2FontList), so
 * only files that changed are opened on later startups.  No omnijar and no
 * IPC font list (the port is single-process).
 */
class gfxMorphOSFontList final : public gfxPlatformFontList
{
public:
    gfxMorphOSFontList();
    virtual ~gfxMorphOSFontList();

    static gfxMorphOSFontList* PlatformFontList() {
        return static_cast<gfxMorphOSFontList*>(
            gfxPlatformFontList::PlatformFontList());
    }

    // look up a font by name on the host platform
    virtual gfxFontEntry* LookupLocalFont(const nsAString& aFontName,
                                          uint16_t aWeight,
                                          int16_t aStretch,
                                          uint8_t aStyle) override;

    // create a new platform font from downloaded data (@font-face);
    // this method is responsible to ensure aFontData is free()'d
    virtual gfxFontEntry* MakePlatformFont(const nsAString& aFontName,
                                           uint16_t aWeight,
                                           int16_t aStretch,
                                           uint8_t aStyle,
                                           const uint8_t* aFontData,
                                           uint32_t aLength) override;

    // One-time FT_Init_FreeType, shared by the font list and the font
    // entries (mirrors gfxFcPlatformFontList::GetFTLibrary()).  The returned
    // library stays valid for the process lifetime; see ShutdownFTLibrary().
    static FT_Library GetFTLibrary();

    // FT_Done_FreeType counterpart of GetFTLibrary().  Note that this is
    // only safe once cairo can no longer hold FT_Faces created from this
    // library; see gfxMorphOSFontList.cpp for the details.
    static void ShutdownFTLibrary();

protected:
    // initialize font lists by scanning the system font directories
    virtual nsresult InitFontListForPlatform() override;

    virtual gfxFontFamily*
    GetDefaultFontForPlatform(const gfxFontStyle* aStyle) override;

private:
    void FindFonts();
    void FindFontsInDir(const nsCString& aDir);
    void AppendFacesFromFontFile(const nsCString& aFileName);
    void AppendFacesFromCachedFaceList(const nsCString& aFileName,
                                       const nsCString& aFaceList);
    void AddFaceToList(const nsCString& aEntryName, uint32_t aIndex,
                       FT_Face aFace, nsCString* aFaceList);
    gfxFontFamily* AddEntryToFamily(MorphOSFontEntry* aFontEntry,
                                    const nsAString& aFamilyKey);
    void RegisterMetricAliases();

    FontNameCache* mFontNameCache;
};

#endif /* GFX_MORPHOSFONTLIST_H */
