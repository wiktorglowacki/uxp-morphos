/* -*- Mode: C++; tab-width: 20; indent-tabs-mode: nil; c-basic-offset: 4 -*-
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * MorphOS font list — adapted from the Android gfxFT2FontList.cpp.
 *
 * Differences from the Android original:
 *   - no omnijar or hidden families; bundled fonts are read from GRE/fonts;
 *   - no IPC font list (FontListEntry / ContentChild) — the port is
 *     single-process;
 *   - the font instance class is gfxMorphOSFont : gfxFT2FontBase
 *     (GTK-style, keeps the generic shaper chain) instead of Android's
 *     FT-kerning-only gfxFT2Font in gfxFT2Fonts.cpp, which is Android-bound
 *     and must stay out of the MorphOS build.
 *
 * APIs this file was written against, as they exist in this tree
 * (FF52/UXP code base — re-check before adapting further):
 *
 *   gfxFT2FontBase::gfxFT2FontBase(cairo_scaled_font_t* aScaledFont,
 *                                  gfxFontEntry* aFontEntry,
 *                                  const gfxFontStyle* aFontStyle);
 *       // gfxFT2FontBase.h:16-18.  NOTE: this tree stores a raw
 *       // cairo_scaled_font_t* (referenced by the ctor) and raw FT_Face
 *       // pointers; there is no RefPtr<FT_Face> here (that is later UXP).
 *
 *   class gfxFT2LockedFace {                       // gfxFT2Utils.h:23-92
 *       explicit gfxFT2LockedFace(gfxFT2FontBase* aFont);   // :25
 *       FT_Face get();                                      // :36
 *       uint32_t GetGlyph(uint32_t aCharCode);              // :43
 *       uint32_t GetUVSGlyph(uint32_t, uint32_t);           // :47
 *       void GetMetrics(gfxFont::Metrics*, uint32_t*);      // :49
 *       gfxFloat XScale();                                  // :53
 *   };
 *
 *   virtual already_AddRefed<mozilla::gfx::ScaledFont>
 *   gfxFont::GetScaledFont(DrawTarget* aTarget) = 0;         // gfxFont.h:1830
 *
 *   Factory::CreateScaledFontForNativeFont(const NativeFont&, Float)
 *       // with NativeFontType::CAIRO_FONT_FACE — Factory.cpp:544-548,
 *       // compiled because gfx/2d/moz.build:214 always defines USE_CAIRO.
 *
 *   virtual gfxFontFamily*
 *   gfxPlatformFontList::GetDefaultFontForPlatform(const gfxFontStyle*) = 0;
 *                                                    // gfxPlatformFontList.h:408
 *   void gfxPlatformFontList::ResolveGenericFontNames(
 *       mozilla::FontFamilyType, eFontPrefLang,
 *       nsTArray<RefPtr<gfxFontFamily>>*);             // gfxPlatformFontList.h:378
 *   gfxCharacterMap* gfxPlatformFontList::FindCharMap(gfxCharacterMap*); // :186
 *
 *   virtual gfxFont* gfxFontEntry::CreateFontInstance(
 *       const gfxFontStyle*, bool aNeedsBold) = 0;     // gfxFontEntry.h
 *   virtual nsresult gfxFontEntry::ReadCMAP(FontInfoData*);
 *   virtual hb_blob_t* gfxFontEntry::GetFontTable(uint32_t);
 *   virtual nsresult gfxFontEntry::CopyFontTable(uint32_t, nsTArray<uint8_t>&);
 */

#include "mozilla/ArrayUtils.h"
#include "mozilla/Logging.h"
#include "mozilla/MemoryReporting.h"
#include "mozilla/scache/StartupCache.h"

#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TAGS_H
#include FT_TRUETYPE_TABLES_H
#include "cairo-ft.h"

#include "gfxMorphOSFontList.h"
#include "gfxFT2FontBase.h"
#include "gfxFT2Utils.h"
#include "gfxFontConstants.h"
#include "gfxFontUtils.h"
#include "gfxPlatform.h"
#include "nsDirectoryServiceDefs.h"
#include "nsClassHashtable.h"
#include "nsDirectoryServiceUtils.h"
#include "nsReadableUtils.h"
#include "nsTArray.h"
#include "nsUnicharUtils.h"

using namespace mozilla;
using namespace mozilla::gfx;

static LazyLogModule sFontInfoLog("fontInfoLog");

#undef LOG
#define LOG(args) MOZ_LOG(sFontInfoLog, mozilla::LogLevel::Debug, args)

static cairo_user_data_key_t sFTUserFontDataKey;

// The process-wide FreeType library, created on first use (see
// gfxMorphOSFontList::GetFTLibrary()).  It is deliberately not shut down
// while cairo may still hold FT_Faces created from it: cairo's font-face
// caches can outlive gfxPlatformFontList::Shutdown(), and their destroy
// callbacks call FT_Done_Face.  sFacesGivenToCairo records whether any face
// was ever handed to cairo; when none was, ShutdownFTLibrary() is safe (and
// is called from ~gfxMorphOSFontList()).
static FT_Library sFTLibrary = nullptr;
static bool sFacesGivenToCairo = false;

static inline void
BuildKeyNameFromFontName(nsAString& aName)
{
    ToLowerCase(aName);
}

// Helper to access the FT_Face for a given MorphOSFontEntry, creating a
// temporary face if the entry does not have one yet.  This allows us to read
// font names, tables, etc. without permanently instantiating a FT_Face for
// every installed font and consuming memory long-term.  It may fail
// (resulting in a null FT_Face), e.g. if the file was removed at runtime.
class AutoFTFace
{
public:
    explicit AutoFTFace(MorphOSFontEntry* aFontEntry)
        : mFace(nullptr),
          mOwnsFace(false)
    {
        if (aFontEntry->mFTFace) {
            mFace = aFontEntry->mFTFace;
            return;
        }

        NS_ASSERTION(!aFontEntry->mFilename.IsEmpty(),
                     "can't use AutoFTFace for fonts without a filename");

        FT_Library ft = gfxMorphOSFontList::GetFTLibrary();
        if (!ft) {
            return;
        }

        if (FT_Err_Ok != FT_New_Face(ft, aFontEntry->mFilename.get(),
                                     aFontEntry->mFTFontIndex, &mFace)) {
            NS_WARNING("failed to create freetype face");
            mFace = nullptr;
            return;
        }
        if (FT_Err_Ok != FT_Select_Charmap(mFace, FT_ENCODING_UNICODE)) {
            NS_WARNING("failed to select Unicode charmap");
        }
        mOwnsFace = true;
    }

    ~AutoFTFace()
    {
        if (mFace && mOwnsFace) {
            FT_Done_Face(mFace);
        }
    }

    operator FT_Face() { return mFace; }

    // If we 'forget' the FT_Face (ownership is handed over to cairo), we do
    // not free anything else: the face becomes the responsibility of the new
    // owner, and is destroyed by FTFontDestroyFunc when the cairo font face
    // is destroyed.
    FT_Face forget()
    {
        NS_ASSERTION(mOwnsFace, "can't forget() when we didn't own the face");
        mOwnsFace = false;
        return mFace;
    }

private:
    FT_Face mFace;
    bool mOwnsFace;
};

/*
 * MorphOSFontEntry
 * gfxFontEntry subclass for a face that FreeType can render, associated
 * with a face index in a file (.ttf/.otf/.ttc).  Installed faces are not
 * instantiated until actually needed; data fonts (@font-face) own their
 * FT_Face and data from the start.
 */

cairo_scaled_font_t*
MorphOSFontEntry::CreateScaledFont(const gfxFontStyle* aStyle)
{
    cairo_font_face_t* cairoFace = CairoFontFace();
    if (!cairoFace) {
        return nullptr;
    }

    cairo_matrix_t sizeMatrix;
    cairo_matrix_t identityMatrix;

    // XXX deal with adjusted size
    cairo_matrix_init_scale(&sizeMatrix, aStyle->size, aStyle->size);
    cairo_matrix_init_identity(&identityMatrix);

    // synthetic oblique by skewing via the font matrix
    bool needsOblique = IsUpright() &&
                        aStyle->style != NS_FONT_STYLE_NORMAL &&
                        aStyle->allowSyntheticStyle;

    if (needsOblique) {
        cairo_matrix_t style;
        cairo_matrix_init(&style,
                          1,                //xx
                          0,                //yx
                          -1 * OBLIQUE_SKEW_FACTOR, //xy
                          1,                //yy
                          0,                //x0
                          0);               //y0
        cairo_matrix_multiply(&sizeMatrix, &sizeMatrix, &style);
    }

    cairo_font_options_t* fontOptions = cairo_font_options_create();

    if (gfxPlatform::GetPlatform()->RequiresLinearZoom()) {
        cairo_font_options_set_hint_metrics(fontOptions,
                                            CAIRO_HINT_METRICS_OFF);
    }

    cairo_scaled_font_t* scaledFont =
        cairo_scaled_font_create(cairoFace, &sizeMatrix, &identityMatrix,
                                 fontOptions);
    cairo_font_options_destroy(fontOptions);

    NS_ASSERTION(cairo_scaled_font_status(scaledFont) == CAIRO_STATUS_SUCCESS,
                 "Failed to make scaled font");

    return scaledFont;
}

MorphOSFontEntry::~MorphOSFontEntry()
{
    // Do nothing for mFTFace here: FTFontDestroyFunc is called by cairo.
    mFTFace = nullptr;

    if (mFontFace) {
        cairo_font_face_destroy(mFontFace);
        mFontFace = nullptr;
    }
}

gfxFont*
MorphOSFontEntry::CreateFontInstance(const gfxFontStyle* aFontStyle,
                                     bool aNeedsBold)
{
    cairo_scaled_font_t* scaledFont = CreateScaledFont(aFontStyle);
    if (!scaledFont) {
        return nullptr;
    }
    gfxFont* font = new gfxMorphOSFont(scaledFont, this, aFontStyle,
                                       aNeedsBold);
    cairo_scaled_font_destroy(scaledFont);
    return font;
}

/* static */
MorphOSFontEntry*
MorphOSFontEntry::CreateFontEntry(const nsAString& aFontName,
                                  uint16_t aWeight,
                                  int16_t aStretch,
                                  uint8_t aStyle,
                                  const uint8_t* aFontData,
                                  uint32_t aLength)
{
    // Ownership of aFontData is passed in here; the font entry must retain
    // it as long as the FT_Face needs it, and it is freed by the
    // FTUserFontData attached to the cairo font face — or right here if the
    // face cannot be created.
    FT_Library ft = gfxMorphOSFontList::GetFTLibrary();
    if (!ft) {
        free((void*)aFontData);
        return nullptr;
    }

    FT_Face face;
    FT_Error error = FT_New_Memory_Face(ft, aFontData, aLength, 0, &face);
    if (error != FT_Err_Ok) {
        free((void*)aFontData);
        return nullptr;
    }
    if (FT_Err_Ok != FT_Select_Charmap(face, FT_ENCODING_UNICODE)) {
        FT_Done_Face(face);
        free((void*)aFontData);
        return nullptr;
    }
    // Create our MorphOSFontEntry, which inherits the name of the userfont
    // entry as it's not guaranteed that the face has valid names (bug 737315)
    MorphOSFontEntry* fe =
        MorphOSFontEntry::CreateFontEntry(face, nullptr, 0, aFontName,
                                          aFontData);
    if (!fe) {
        FT_Done_Face(face);
        free((void*)aFontData);
        return nullptr;
    }
    fe->mStyle = aStyle;
    fe->mWeight = aWeight;
    fe->mStretch = aStretch;
    fe->mIsDataUserFont = true;
    return fe;
}

class FTUserFontData
{
public:
    FTUserFontData(FT_Face aFace, const uint8_t* aData)
        : mFace(aFace), mFontData(aData)
    {
    }

    ~FTUserFontData()
    {
        FT_Done_Face(mFace);
        if (mFontData) {
            free((void*)mFontData);
        }
    }

    const uint8_t* FontData() const { return mFontData; }

private:
    FT_Face mFace;
    const uint8_t* mFontData;
};

static void
FTFontDestroyFunc(void* data)
{
    FTUserFontData* userFontData = static_cast<FTUserFontData*>(data);
    delete userFontData;
}

// Helpers to extract font entry properties from an FT_Face
static bool
FTFaceIsItalic(FT_Face aFace)
{
    return !!(aFace->style_flags & FT_STYLE_FLAG_ITALIC);
}

static uint16_t
FTFaceGetWeight(FT_Face aFace)
{
    TT_OS2* os2 = static_cast<TT_OS2*>(FT_Get_Sfnt_Table(aFace, ft_sfnt_os2));
    uint16_t os2weight = 0;
    if (os2 && os2->version != 0xffff) {
        // Technically, only 100 to 900 are valid, but some fonts have this
        // set wrong -- e.g. "Microsoft Logo Bold Italic" has it set to 6
        // instead of 600.  We try to be nice and handle that as well.
        if (os2->usWeightClass >= 100 && os2->usWeightClass <= 900) {
            os2weight = os2->usWeightClass;
        } else if (os2->usWeightClass >= 1 && os2->usWeightClass <= 9) {
            os2weight = os2->usWeightClass * 100;
        }
    }

    uint16_t result;
    if (os2weight != 0) {
        result = os2weight;
    } else if (aFace->style_flags & FT_STYLE_FLAG_BOLD) {
        result = 700;
    } else {
        result = 400;
    }

    NS_ASSERTION(result >= 100 && result <= 900, "Invalid weight in font!");

    return result;
}

// Used to create the font entry for installed faces when iterating over the
// fonts directories.  We use the FT_Face to retrieve the details needed for
// the font entry, but unless we have been passed font data (i.e. for a user
// font), we do *not* save a reference to it, nor create a cairo face, as we
// don't want to keep a freetype face for every installed font permanently.
/* static */
MorphOSFontEntry*
MorphOSFontEntry::CreateFontEntry(FT_Face aFace,
                                  const char* aFilename, uint8_t aIndex,
                                  const nsAString& aName,
                                  const uint8_t* aFontData)
{
    MorphOSFontEntry* fe = new MorphOSFontEntry(aName);
    fe->mStyle = (FTFaceIsItalic(aFace) ?
                  NS_FONT_STYLE_ITALIC : NS_FONT_STYLE_NORMAL);
    fe->mWeight = FTFaceGetWeight(aFace);
    if (aFilename) {
        fe->mFilename = aFilename;
    }
    fe->mFTFontIndex = aIndex;

    if (aFontData) {
        fe->mFTFace = aFace;
        int flags = gfxPlatform::GetPlatform()->FontHintingEnabled() ?
                    FT_LOAD_DEFAULT :
                    (FT_LOAD_NO_AUTOHINT | FT_LOAD_NO_HINTING);
        fe->mFontFace = cairo_ft_font_face_create_for_ft_face(aFace, flags);
        FTUserFontData* userFontData = new FTUserFontData(aFace, aFontData);
        cairo_font_face_set_user_data(fe->mFontFace, &sFTUserFontDataKey,
                                      userFontData, FTFontDestroyFunc);
        sFacesGivenToCairo = true;
    }

    return fe;
}

// Construct the font entry name for an installed font from the names in the
// FT_Face, then create the MorphOSFontEntry.
static MorphOSFontEntry*
CreateNamedFontEntry(FT_Face aFace, const char* aFilename, uint8_t aIndex)
{
    if (!aFace->family_name) {
        return nullptr;
    }
    nsAutoString fontName;
    AppendUTF8toUTF16(aFace->family_name, fontName);
    if (aFace->style_name && strcmp("Regular", aFace->style_name)) {
        fontName.Append(' ');
        AppendUTF8toUTF16(aFace->style_name, fontName);
    }
    return MorphOSFontEntry::CreateFontEntry(aFace, aFilename, aIndex,
                                             fontName);
}

cairo_font_face_t*
MorphOSFontEntry::CairoFontFace()
{
    if (!mFontFace) {
        AutoFTFace face(this);
        if (!face) {
            return nullptr;
        }
        mFTFace = face.forget();
        int flags = gfxPlatform::GetPlatform()->FontHintingEnabled() ?
                    FT_LOAD_DEFAULT :
                    (FT_LOAD_NO_AUTOHINT | FT_LOAD_NO_HINTING);
        mFontFace = cairo_ft_font_face_create_for_ft_face(face, flags);
        FTUserFontData* userFontData = new FTUserFontData(face, nullptr);
        cairo_font_face_set_user_data(mFontFace, &sFTUserFontDataKey,
                                      userFontData, FTFontDestroyFunc);
        sFacesGivenToCairo = true;
    }
    return mFontFace;
}

// Complex scripts will not render correctly unless Graphite or OpenType
// layout tables are present.  For OpenType, we also check that the GSUB
// table supports the relevant script tag, to avoid using things like
// Arial Unicode MS for Lao (it has the characters, but lacks OpenType
// support).  (Copied/modified from gfxMacPlatformFontList.mm.)
nsresult
MorphOSFontEntry::ReadCMAP(FontInfoData* aFontInfoData)
{
    if (mCharacterMap) {
        return NS_OK;
    }

    RefPtr<gfxCharacterMap> charmap = new gfxCharacterMap();

    AutoTArray<uint8_t, 16384> buffer;
    nsresult rv = CopyFontTable(TTAG_cmap, buffer);

    if (NS_SUCCEEDED(rv)) {
        bool unicodeFont;
        bool symbolFont;
        rv = gfxFontUtils::ReadCMAP(buffer.Elements(), buffer.Length(),
                                    *charmap, mUVSOffset,
                                    unicodeFont, symbolFont);
    }

    if (NS_SUCCEEDED(rv) && !HasGraphiteTables()) {
        // We assume a Graphite font knows what it's doing, and provides
        // whatever shaping is needed for the characters it supports, so only
        // check/clear the complex-script ranges for non-Graphite fonts.
        bool hasGSUB = HasFontTable(TRUETYPE_TAG('G','S','U','B'));

        for (const ScriptRange* sr = gfxPlatformFontList::sComplexScriptRanges;
             sr->rangeStart; sr++) {
            // check to see if the cmap includes complex script codepoints
            if (charmap->TestRange(sr->rangeStart, sr->rangeEnd)) {
                // We check for GSUB here, as GPOS alone would not be ok.
                if (hasGSUB && SupportsScriptInGSUB(sr->tags, sr->numTags)) {
                    continue;
                }
                charmap->ClearRange(sr->rangeStart, sr->rangeEnd);
            }
        }
    }

    mHasCmapTable = NS_SUCCEEDED(rv);
    if (mHasCmapTable) {
        gfxPlatformFontList* pfl = gfxPlatformFontList::PlatformFontList();
        mCharacterMap = pfl->FindCharMap(charmap);
    } else {
        // if error occurred, initialize to null cmap
        mCharacterMap = new gfxCharacterMap();
    }
    return rv;
}

nsresult
MorphOSFontEntry::CopyFontTable(uint32_t aTableTag, nsTArray<uint8_t>& aBuffer)
{
    AutoFTFace face(this);
    if (!face) {
        return NS_ERROR_FAILURE;
    }

    FT_Error status;
    FT_ULong len = 0;
    status = FT_Load_Sfnt_Table(face, aTableTag, 0, nullptr, &len);
    if (status != FT_Err_Ok || len == 0) {
        return NS_ERROR_FAILURE;
    }

    if (!aBuffer.SetLength(len, fallible)) {
        return NS_ERROR_OUT_OF_MEMORY;
    }
    uint8_t* buf = aBuffer.Elements();
    status = FT_Load_Sfnt_Table(face, aTableTag, 0, buf, &len);
    NS_ENSURE_TRUE(status == FT_Err_Ok, NS_ERROR_FAILURE);

    return NS_OK;
}

hb_blob_t*
MorphOSFontEntry::GetFontTable(uint32_t aTableTag)
{
    if (mFontFace) {
        // if there's a cairo font face, we may be able to return a blob that
        // just wraps a range of the attached user font data
        FTUserFontData* userFontData = static_cast<FTUserFontData*>(
            cairo_font_face_get_user_data(mFontFace, &sFTUserFontDataKey));
        if (userFontData && userFontData->FontData()) {
            return gfxFontUtils::GetTableFromFontData(userFontData->FontData(),
                                                      aTableTag);
        }
    }

    // otherwise, use the default method (which in turn will call our
    // implementation of CopyFontTable)
    return gfxFontEntry::GetFontTable(aTableTag);
}

void
MorphOSFontEntry::AddSizeOfExcludingThis(MallocSizeOf aMallocSizeOf,
                                         FontListSizes* aSizes) const
{
    gfxFontEntry::AddSizeOfExcludingThis(aMallocSizeOf, aSizes);
    aSizes->mFontListSize +=
        mFilename.SizeOfExcludingThisIfUnshared(aMallocSizeOf);
}

void
MorphOSFontEntry::AddSizeOfIncludingThis(MallocSizeOf aMallocSizeOf,
                                         FontListSizes* aSizes) const
{
    aSizes->mFontListSize += aMallocSizeOf(this);
    AddSizeOfExcludingThis(aMallocSizeOf, aSizes);
}

/*
 * gfxMorphOSFont: a gfxFT2FontBase instance.  The Azure scaled font is
 * created from the cairo scaled font with the same "native cairo font face"
 * path Android's gfxFT2Font uses.
 */

gfxMorphOSFont::gfxMorphOSFont(cairo_scaled_font_t* aScaledFont,
                               gfxFontEntry* aFontEntry,
                               const gfxFontStyle* aFontStyle,
                               bool aNeedsBold)
    : gfxFT2FontBase(aScaledFont, aFontEntry, aFontStyle)
{
    // Unlike GTK's fontconfig path there is no cairo/FT "embolden" property
    // here, so let the text-run code apply synthetic bold by double-drawing.
    mApplySyntheticBold = aNeedsBold;
}

gfxMorphOSFont::~gfxMorphOSFont()
{
}

already_AddRefed<ScaledFont>
gfxMorphOSFont::GetScaledFont(DrawTarget* aTarget)
{
    if (!mAzureScaledFont) {
        NativeFont nativeFont;
        nativeFont.mType = NativeFontType::CAIRO_FONT_FACE;
        nativeFont.mFont = GetCairoScaledFont();
        mAzureScaledFont =
            Factory::CreateScaledFontForNativeFont(nativeFont,
                                                   GetAdjustedSize());
    }

    RefPtr<ScaledFont> scaledFont(mAzureScaledFont);
    return scaledFont.forget();
}

/***************************************************************
 *
 * gfxMorphOSFontList
 *
 */

/*
 * Startup cache for the font list, ported from the Android FontNameCache in
 * gfxFT2FontList.cpp: per font file we keep its face list (family key, entry
 * name, face index, italic, weight, stretch) with the file's mtime and size as
 * the validator.  When both still match, the entries are rebuilt from the
 * string and the file is never opened -- an FT_New_Face costs ~10 ms on a G4,
 * and a stock system has 181 files.  A file that changed, or whose mtime/size
 * cannot be read, takes the FreeType path and is cached again; with no
 * StartupCache at all the scan behaves exactly as it did before.
 *
 * The data is written once, at the end of FindFonts(), so the shutdown timer
 * that flushes it starts at startup rather than at exit; a cache file that
 * does not exist yet is also written synchronously by ~StartupCache.
 */

#define FONT_NAME_CACHE_KEY "font.cached-list"

class FontNameCache
{
public:
    FontNameCache()
        : mCache(mozilla::scache::StartupCache::GetSingleton()),
          mReadBytes(0), mFiles(0), mHits(0), mNoStat(0), mWriteNeeded(false)
    {
        if (mCache) {
            ReadCache();
        }
    }

    bool Enabled() const { return !!mCache; }

    // Recover the face list of a file whose mtime and size still match what
    // was stored.  aHaveStat is false when stat() failed: the caller opens the
    // file as before, and nothing is cached for it (no way to notice a change).
    bool Lookup(const nsCString& aFileName, bool aHaveStat,
                uint32_t aTimestamp, uint32_t aFilesize, nsCString& aFaceList)
    {
        if (!mCache) {
            return false;
        }
        mFiles++;
        if (!aHaveStat) {
            mNoStat++;
            return false;
        }
        FileEntry* entry = mMap.Get(aFileName);
        if (!entry) {
            return false;
        }
        // the file is still there, so keep its entry in the next write
        entry->mExists = true;
        if (entry->mTimestamp != aTimestamp || entry->mFilesize != aFilesize) {
            return false;
        }
        aFaceList.Assign(entry->mFaceList);
        mHits++;
        return true;
    }

    void Store(const nsCString& aFileName, const nsCString& aFaceList,
               uint32_t aTimestamp, uint32_t aFilesize)
    {
        FileEntry* entry = mMap.LookupOrAdd(aFileName);
        entry->mFaceList.Assign(aFaceList);
        entry->mTimestamp = aTimestamp;
        entry->mFilesize = aFilesize;
        entry->mExists = true;
        mWriteNeeded = true;
    }

    void Write()
    {
        if (!mWriteNeeded) {
            return;
        }

        nsCString buf;
        for (auto iter = mMap.Iter(); !iter.Done(); iter.Next()) {
            FileEntry* entry = iter.Data().get();
            if (!entry->mExists) {
                // skip files this run did not find (removed, or unreadable)
                continue;
            }
            buf.Append(iter.Key());
            buf.Append(';');
            buf.Append(entry->mFaceList);
            buf.Append(';');
            buf.AppendInt(entry->mTimestamp);
            buf.Append(';');
            buf.AppendInt(entry->mFilesize);
            buf.Append(';');
        }
        mCache->PutBuffer(FONT_NAME_CACHE_KEY, buf.get(), buf.Length() + 1);
    }

    void Trace() const
    {
        MorphOSTrace("fonts: cache=%s read=%d files=%d hits=%d opened=%d "
                     "nostat=%d",
                     mCache ? "on" : "off", (int)mReadBytes, (int)mFiles,
                     (int)mHits, (int)(mFiles - mHits), (int)mNoStat);
    }

private:
    struct FileEntry
    {
        FileEntry() : mTimestamp(0), mFilesize(0), mExists(false) {}

        nsCString mFaceList;
        uint32_t mTimestamp;
        uint32_t mFilesize;
        bool mExists;
    };

    typedef nsClassHashtable<nsCStringHashKey, FileEntry> FileMap;

    void ReadCache()
    {
        uint32_t size = 0;
        UniquePtr<char[]> buf;
        if (NS_FAILED(mCache->GetBuffer(FONT_NAME_CACHE_KEY, &buf, &size)) ||
            !buf) {
            return;
        }
        mReadBytes = size;

        const char* beginning = buf.get();
        const char* end = strchr(beginning, ';');
        while (end) {
            nsCString filename(beginning, end - beginning);
            beginning = end + 1;
            if (!(end = strchr(beginning, ';'))) {
                break;
            }
            nsCString faceList(beginning, end - beginning);
            beginning = end + 1;
            if (!(end = strchr(beginning, ';'))) {
                break;
            }
            uint32_t timestamp = strtoul(beginning, nullptr, 10);
            beginning = end + 1;
            if (!(end = strchr(beginning, ';'))) {
                break;
            }
            uint32_t filesize = strtoul(beginning, nullptr, 10);

            FileEntry* entry = mMap.LookupOrAdd(filename);
            entry->mFaceList.Assign(faceList);
            entry->mTimestamp = timestamp;
            entry->mFilesize = filesize;

            beginning = end + 1;
            end = strchr(beginning, ';');
        }
    }

    FileMap mMap;
    mozilla::scache::StartupCache* mCache;
    uint32_t mReadBytes;
    uint32_t mFiles;
    uint32_t mHits;
    uint32_t mNoStat;
    bool mWriteNeeded;
};

/* static */ FT_Library
gfxMorphOSFontList::GetFTLibrary()
{
    if (!sFTLibrary) {
        FT_Library library = nullptr;
        if (FT_Init_FreeType(&library) != FT_Err_Ok) {
            NS_WARNING("failed to initialize the FreeType library");
            return nullptr;
        }
        sFTLibrary = library;
    }
    return sFTLibrary;
}

/* static */ void
gfxMorphOSFontList::ShutdownFTLibrary()
{
    if (sFTLibrary) {
        FT_Done_FreeType(sFTLibrary);
        sFTLibrary = nullptr;
    }
}

gfxMorphOSFontList::gfxMorphOSFontList()
    // No fullname/PostScript name tables: LookupLocalFont walks the face
    // names directly, like the Android list does.
    : gfxPlatformFontList(false),
      mFontNameCache(nullptr)
{
}

gfxMorphOSFontList::~gfxMorphOSFontList()
{
    delete mFontNameCache;

    // Only safe while no FT_Face has been handed to cairo: cairo's font-face
    // caches can outlive gfxPlatformFontList::Shutdown() (their destroy
    // callbacks still call FT_Done_Face), and even at application shutdown
    // cairo_debug_reset_static_data() runs only after this destructor, from
    // ~gfxPlatform.  Once a face has been given to cairo the library is
    // intentionally left alive; the OS reclaims it at process exit.
    if (!sFacesGivenToCairo) {
        ShutdownFTLibrary();
    }
}

// Add all faces of one font file to the family list, from the startup cache
// when the file is unchanged.  Face fields are the ones AddFaceToList derived
// from the FT_Face; the face itself is not opened until the glyphs are wanted
// (AutoFTFace), which is what makes a cache hit cost microseconds.
void
gfxMorphOSFontList::AppendFacesFromFontFile(const nsCString& aFileName)
{
    bool haveStat = false;
    uint32_t timestamp = 0;
    uint32_t filesize = 0;
    if (mFontNameCache && mFontNameCache->Enabled()) {
        struct stat st;
        if (stat(aFileName.get(), &st) == 0) {
            haveStat = true;
            timestamp = (uint32_t)st.st_mtime;
            filesize = (uint32_t)st.st_size;
        }
        nsCString cachedFaceList;
        if (mFontNameCache->Lookup(aFileName, haveStat, timestamp, filesize,
                                   cachedFaceList)) {
            LOG(("(fontinit) using cached font info for %s", aFileName.get()));
            AppendFacesFromCachedFaceList(aFileName, cachedFaceList);
            return;
        }
    }

    FT_Library ftLibrary = GetFTLibrary();
    if (!ftLibrary) {
        return;
    }

    // One open serves the whole file: an index-0 face knows how many faces
    // the file holds, and a single-face TTF (.ttf/.otf, nearly all of them)
    // needs no second open at all.  Only a real collection (.ttc) pays for
    // one handle per extra face.
    FT_Face face;
    if (FT_Err_Ok != FT_New_Face(ftLibrary, aFileName.get(), 0, &face)) {
        LOG(("(fontinit) could not read font file %s", aFileName.get()));
        return;
    }

    nsCString faceList;
    FT_Long numFaces = face->num_faces;
    AddFaceToList(aFileName, 0, face, &faceList);
    FT_Done_Face(face);

    for (FT_Long i = 1; i < numFaces; i++) {
        if (FT_Err_Ok != FT_New_Face(ftLibrary, aFileName.get(), i, &face)) {
            continue;
        }
        AddFaceToList(aFileName, i, face, &faceList);
        FT_Done_Face(face);
    }

    if (mFontNameCache && haveStat && !faceList.IsEmpty()) {
        mFontNameCache->Store(aFileName, faceList, timestamp, filesize);
    }
}

// Serialize one face for the cached face list: family key (already
// lowercased), entry name, index, italic, weight, stretch.
static void
AppendToFaceList(nsCString& aFaceList, const nsString& aFamilyKey,
                 MorphOSFontEntry* aFontEntry)
{
    aFaceList.Append(NS_ConvertUTF16toUTF8(aFamilyKey));
    aFaceList.Append(',');
    aFaceList.Append(NS_ConvertUTF16toUTF8(aFontEntry->Name()));
    aFaceList.Append(',');
    aFaceList.AppendInt(aFontEntry->mFTFontIndex);
    aFaceList.Append(',');
    aFaceList.Append(aFontEntry->IsItalic() ? '1' : '0');
    aFaceList.Append(',');
    aFaceList.AppendInt(aFontEntry->Weight());
    aFaceList.Append(',');
    aFaceList.AppendInt(aFontEntry->Stretch());
    aFaceList.Append(',');
}

// Inverse of AppendToFaceList: rebuild the entries of an unchanged file
// without FreeType.
void
gfxMorphOSFontList::AppendFacesFromCachedFaceList(const nsCString& aFileName,
                                                  const nsCString& aFaceList)
{
    const char* beginning = aFaceList.get();
    const char* end = strchr(beginning, ',');
    while (end) {
        nsCString familyKey(beginning, end - beginning);
        beginning = end + 1;
        if (!(end = strchr(beginning, ','))) {
            break;
        }
        nsCString faceName(beginning, end - beginning);
        beginning = end + 1;
        if (!(end = strchr(beginning, ','))) {
            break;
        }
        uint32_t index = strtoul(beginning, nullptr, 10);
        beginning = end + 1;
        if (!(end = strchr(beginning, ','))) {
            break;
        }
        bool italic = (*beginning != '0');
        beginning = end + 1;
        if (!(end = strchr(beginning, ','))) {
            break;
        }
        uint16_t weight = (uint16_t)strtoul(beginning, nullptr, 10);
        beginning = end + 1;
        if (!(end = strchr(beginning, ','))) {
            break;
        }
        int16_t stretch = (int16_t)strtol(beginning, nullptr, 10);

        RefPtr<MorphOSFontEntry> fe =
            new MorphOSFontEntry(NS_ConvertUTF8toUTF16(faceName));
        fe->mFilename = aFileName;
        fe->mFTFontIndex = (uint8_t)index;
        fe->mStyle = italic ? NS_FONT_STYLE_ITALIC : NS_FONT_STYLE_NORMAL;
        fe->mWeight = weight;
        fe->mStretch = stretch;
        AddEntryToFamily(fe, NS_ConvertUTF8toUTF16(familyKey));

        beginning = end + 1;
        end = strchr(beginning, ',');
    }
}

// Put a face into its family, creating the family on first sight.  Shared by
// the FreeType and the startup-cache path so both build the same list.
gfxFontFamily*
gfxMorphOSFontList::AddEntryToFamily(MorphOSFontEntry* aFontEntry,
                                     const nsAString& aFamilyKey)
{
    RefPtr<gfxFontFamily> family = mFontFamilies.GetWeak(aFamilyKey);
    if (!family) {
        family = new gfxFontFamily(aFamilyKey);
        mFontFamilies.Put(aFamilyKey, family);
        if (mBadUnderlineFamilyNames.Contains(aFamilyKey)) {
            family->SetBadUnderlineFamily();
        }
    }
    family->AddFontEntry(aFontEntry);
    if (family->IsBadUnderlineFamily()) {
        aFontEntry->mIsBadUnderlineFont = true;
    }

    LOG(("(fontinit) added (%s) to family (%s) with style: %s weight: %d "
         "stretch: %d",
         NS_ConvertUTF16toUTF8(aFontEntry->Name()).get(),
         NS_ConvertUTF16toUTF8(family->Name()).get(),
         aFontEntry->IsItalic() ? "italic" : "normal",
         aFontEntry->Weight(), aFontEntry->Stretch()));

    return family;
}

// Given the freetype face corresponding to a filename and face index, add
// the face to the available font list.
void
gfxMorphOSFontList::AddFaceToList(const nsCString& aEntryName, uint32_t aIndex,
                                  FT_Face aFace, nsCString* aFaceList)
{
    if (FT_Err_Ok != FT_Select_Charmap(aFace, FT_ENCODING_UNICODE)) {
        // ignore faces that don't support a Unicode charmap
        return;
    }

    // build the font entry name and create a MorphOSFontEntry, but do -not-
    // keep a reference to the FT_Face
    RefPtr<MorphOSFontEntry> fe =
        CreateNamedFontEntry(aFace, aEntryName.get(), aIndex);
    if (!fe) {
        return;
    }

    NS_ConvertUTF8toUTF16 name(aFace->family_name);
    BuildKeyNameFromFontName(name);
    gfxFontFamily* family = AddEntryToFamily(fe, name);
    if (aFaceList) {
        AppendToFaceList(*aFaceList, family->Name(), fe);
    }
}

void
gfxMorphOSFontList::FindFontsInDir(const nsCString& aDir)
{
    DIR* d = opendir(aDir.get());
    if (!d) {
        // Missing directory (or unreadable): keep going; a bare MorphOS
        // install may have only one of the two, or none at all.
        LOG(("(fontinit) could not open font directory %s", aDir.get()));
        return;
    }

    struct dirent* ent = nullptr;
    while ((ent = readdir(d)) != nullptr) {
        const char* ext = strrchr(ent->d_name, '.');
        if (!ext) {
            continue;
        }
        if (strcasecmp(ext, ".ttf") == 0 ||
            strcasecmp(ext, ".otf") == 0 ||
            strcasecmp(ext, ".ttc") == 0) {
            nsCString s(aDir);
            s.Append('/');
            s.Append(ent->d_name);
            AppendFacesFromFontFile(s);
        }
    }

    closedir(d);
}

void
gfxMorphOSFontList::FindFonts()
{
    if (!mFontNameCache) {
        mFontNameCache = new FontNameCache();
    }

    // The two directories OWB's fonts.conf used; libnix resolves the
    // MOSSYS:/SYS: assigns for opendir() and FT_New_Face().
    static const char* sFontDirs[] = {
        "MOSSYS:Fonts/_ttf",
        "SYS:Fonts/_ttf",
    };
    for (unsigned i = 0; i < ArrayLength(sFontDirs); i++) {
        FindFontsInDir(nsCString(sFontDirs[i]));
    }

#ifdef MOZ_BUNDLED_FONTS
    nsCOMPtr<nsIFile> fontDir;
    if (NS_SUCCEEDED(NS_GetSpecialDirectory(NS_GRE_DIR, getter_AddRefs(fontDir))) &&
        NS_SUCCEEDED(fontDir->AppendNative(NS_LITERAL_CSTRING("fonts")))) {
        nsCString path;
        if (NS_SUCCEEDED(fontDir->GetNativePath(path))) {
            FindFontsInDir(path);
        }
    }
#endif

    mFontNameCache->Write();

    // Finalize the families: no "standard font file" ordering here, so all
    // faces are equally eligible and get sorted by weight/style.
    for (auto iter = mFontFamilies.Iter(); !iter.Done(); iter.Next()) {
        RefPtr<gfxFontFamily>& family = iter.Data();
        family->SetHasStyles(true);
        family->SortAvailableFonts();
        family->CheckForSimpleFamily();
    }

    LOG(("(fontinit) found %u font families", mFontFamilies.Count()));
}

// Metric-compatible substitutions for the family names web content asks for.
// These are the pairs fontconfig's 30-metric-aliases.conf resolves (Helvetica
// and Arial to Liberation Sans/Arimo, Times and Times New Roman to Liberation
// Serif, Courier and Courier New to Liberation Mono, Cambria to Caladea,
// Calibri to Carlito, Georgia to Gelasio), flattened so that every alias names
// installed families directly instead of going through an intermediate name.
// Verdana, Tahoma and Segoe UI have no metric clone in the stock set; DejaVu
// Sans is the face they fall back to today and Open Sans is the closest match
// for Segoe UI, so those entries keep the current rendering but make it
// explicit.  Targets are tried in order, and an alias whose targets are all
// absent stays unregistered, so Calibri/Cambria/Georgia behave exactly as
// before on a system without Carlito/Caladea/Gelasio.
struct MetricAliasEntry {
    const char* mAlias;
    const char* mTargets[3];
};

static const MetricAliasEntry sMetricAliases[] = {
    { "Arial",           { "Liberation Sans", "Arimo" } },
    { "Arial MT",        { "Liberation Sans", "Arimo" } },
    { "Helvetica",       { "Liberation Sans", "Arimo" } },
    { "Times New Roman", { "Liberation Serif" } },
    { "Times",           { "Liberation Serif" } },
    { "Courier New",     { "Liberation Mono" } },
    { "Courier",         { "Liberation Mono" } },
    { "Segoe UI",        { "Open Sans", "Noto Sans" } },
    { "Verdana",         { "DejaVu Sans" } },
    { "Tahoma",          { "DejaVu Sans" } },
    { "Calibri",         { "Carlito" } },
    { "Cambria",         { "Caladea" } },
    { "Georgia",         { "Gelasio" } },
};

// Register sMetricAliases as alternative family names.  gfxPlatformFontList
// looks a requested name up in mFontFamilies and then in mOtherFamilyNames, so
// this is all a named family needs; generics are untouched (they come from the
// font.name.* prefs).  Runs after FindFonts(), and before the lazy
// InitOtherFamilyNames() pass, which cannot overwrite a name registered here.
void
gfxMorphOSFontList::RegisterMetricAliases()
{
    for (uint32_t i = 0; i < ArrayLength(sMetricAliases); i++) {
        const MetricAliasEntry& alias = sMetricAliases[i];

        nsAutoString aliasKey;
        GenerateFontListKey(NS_ConvertASCIItoUTF16(alias.mAlias), aliasKey);
        // A real face of that name beats a stand-in, and FindAndAddFamilies()
        // consults the canonical table first anyway.
        RefPtr<gfxFontFamily> installed = mFontFamilies.GetWeak(aliasKey);
        if (installed) {
            continue;
        }

        for (uint32_t j = 0; j < ArrayLength(alias.mTargets); j++) {
            if (!alias.mTargets[j]) {
                break;
            }
            nsAutoString targetKey;
            GenerateFontListKey(NS_ConvertASCIItoUTF16(alias.mTargets[j]),
                                targetKey);
            RefPtr<gfxFontFamily> target = mFontFamilies.GetWeak(targetKey);
            if (!target) {
                continue;
            }
            nsAutoString otherName(NS_ConvertASCIItoUTF16(alias.mAlias));
            AddOtherFamilyName(target, otherName);
            LOG(("(fontinit) metric alias %s -> %s", alias.mAlias,
                 alias.mTargets[j]));
            break;
        }
    }
}

nsresult
gfxMorphOSFontList::InitFontListForPlatform()
{
    FindFonts();
    mFontNameCache->Trace();
    // Face count as well as family count: a cache hit has to rebuild every
    // face, not just every family.
    uint32_t faceCount = 0;
    for (auto iter = mFontFamilies.Iter(); !iter.Done(); iter.Next()) {
        faceCount += iter.Data()->GetFontList().Length();
    }
    MorphOSTrace("fonts: families=%d faces=%d", (int)mFontFamilies.Count(),
                 (int)faceCount);

    RegisterMetricAliases();

    if (mFontFamilies.Count() == 0) {
        // Do not abort startup: without fonts, text falls back to missing-
        // glyph boxes until fonts are installed in the _ttf directories.
        NS_WARNING("no usable fonts in MOSSYS:Fonts/_ttf or SYS:Fonts/_ttf");
    }
    return NS_OK;
}

// called for each family name, based on the assumption that the
// first part of the full name is the family name
gfxFontEntry*
gfxMorphOSFontList::LookupLocalFont(const nsAString& aFontName,
                                    uint16_t aWeight,
                                    int16_t aStretch,
                                    uint8_t aStyle)
{
    MorphOSFontEntry* fontEntry = nullptr;
    nsString fullName(aFontName);

    for (auto iter = mFontFamilies.Iter(); !iter.Done(); iter.Next()) {
        // Check family name, based on the assumption that the
        // first part of the full name is the family name
        RefPtr<gfxFontFamily>& fontFamily = iter.Data();

        // does the family name match up to the length of the family name?
        const nsString& family = fontFamily->Name();
        nsString fullNameFamily;

        fullName.Left(fullNameFamily, family.Length());

        // if so, iterate over faces in this family to see if there is a match
        if (family.Equals(fullNameFamily,
                          nsCaseInsensitiveStringComparator())) {
            nsTArray<RefPtr<gfxFontEntry>>& fontList =
                fontFamily->GetFontList();
            int index, len = fontList.Length();
            for (index = 0; index < len; index++) {
                gfxFontEntry* fe = fontList[index];
                if (!fe) {
                    continue;
                }
                if (fe->Name().Equals(fullName,
                                      nsCaseInsensitiveStringComparator())) {
                    fontEntry = static_cast<MorphOSFontEntry*>(fe);
                    goto searchDone;
                }
            }
        }
    }

searchDone:
    if (!fontEntry) {
        return nullptr;
    }

    // Clone the font entry so that we can then set its style descriptors
    // from the userfont entry rather than the actual font.

    // Ensure existence of mFTFace in the original entry
    fontEntry->CairoFontFace();
    if (!fontEntry->mFTFace) {
        return nullptr;
    }

    MorphOSFontEntry* fe =
        MorphOSFontEntry::CreateFontEntry(fontEntry->mFTFace,
                                          fontEntry->mFilename.get(),
                                          fontEntry->mFTFontIndex,
                                          fontEntry->Name(), nullptr);
    if (fe) {
        fe->mStyle = aStyle;
        fe->mWeight = aWeight;
        fe->mStretch = aStretch;
        fe->mIsLocalUserFont = true;
    }

    return fe;
}

// The default font: without fontconfig there is no substitution database,
// so a generic is resolved by reading the font.name.<generic>.x-western
// prefs through the base-class helper ResolveGenericFontNames (which works
// once a font.name.sans-serif.x-western pref exists for MorphOS), and the
// fallback is the first family that has a Regular face so that a bare
// install still renders text with whatever TTF (Arimo, Bitstream Vera,
// DejaVu...) the _ttf directories hold.
static bool
FamilyHasRegularFace(gfxFontFamily* aFamily)
{
    nsTArray<RefPtr<gfxFontEntry>>& faces = aFamily->GetFontList();
    for (uint32_t i = 0; i < faces.Length(); i++) {
        gfxFontEntry* fe = faces[i];
        if (fe && !fe->IsItalic() && fe->Weight() == 400) {
            return true;
        }
    }
    return false;
}

gfxFontFamily*
gfxMorphOSFontList::GetDefaultFontForPlatform(const gfxFontStyle* aStyle)
{
    AutoTArray<RefPtr<gfxFontFamily>, 4> genericFamilies;
    ResolveGenericFontNames(eFamily_sans_serif, eFontPrefLang_Western,
                            &genericFamilies);
    if (!genericFamilies.IsEmpty()) {
        return genericFamilies[0];
    }

    // No generic mapping: prefer a Regular face, but still return the first
    // family that has any face (the base class would otherwise return an
    // arbitrary family anyway).
    gfxFontFamily* firstFamily = nullptr;
    for (auto iter = mFontFamilies.Iter(); !iter.Done(); iter.Next()) {
        RefPtr<gfxFontFamily>& family = iter.Data();
        if (!firstFamily) {
            firstFamily = family;
        }
        if (FamilyHasRegularFace(family)) {
            return family;
        }
    }
    return firstFamily;
}

gfxFontEntry*
gfxMorphOSFontList::MakePlatformFont(const nsAString& aFontName,
                                     uint16_t aWeight,
                                     int16_t aStretch,
                                     uint8_t aStyle,
                                     const uint8_t* aFontData,
                                     uint32_t aLength)
{
    // The FT2 font needs the font data to persist, so we do NOT free it here
    // but instead pass ownership to the font entry.  Deallocation happens
    // later, when the font face is destroyed; failure paths free() it in
    // MorphOSFontEntry::CreateFontEntry.
    return MorphOSFontEntry::CreateFontEntry(aFontName, aWeight, aStretch,
                                             aStyle, aFontData, aLength);
}
