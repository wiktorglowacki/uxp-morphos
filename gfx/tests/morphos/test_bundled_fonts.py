#!/usr/bin/env python3
"""Run production FindFonts with controlled directory-service/native paths."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[3]
source = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "gfx/thebes/gfxMorphOSFontList.cpp"
text = source.read_text()
start = text.index("void\ngfxMorphOSFontList::FindFonts()")
method = text[start:text.index("\n}\n", start) + 3]

harness = r'''
#include <cassert>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>
#define NS_SUCCEEDED(value) ((value) == 0)
#define NS_LITERAL_CSTRING(value) value
#define NS_GRE_DIR "GreD"
#define LOG(args) ((void)0)
using nsCString = std::string;
template<class T> using RefPtr = std::shared_ptr<T>;
template<class T> struct nsCOMPtr { T* p = nullptr; T* operator->() { return p; } };
template<class T> T** getter_AddRefs(nsCOMPtr<T>& p) { return &p.p; }
template<class T, size_t N> size_t ArrayLength(const T (&)[N]) { return N; }
struct Scenario {
    bool lookup = true, append = true, native = true, present = true;
    std::string gre = "SYS:Applications/PowerFox";
    unsigned lookups = 0, appends = 0, paths = 0;
} scenario;
struct nsIFile {
    std::string path;
    int AppendNative(const char* component) {
        ++scenario.appends;
        assert(std::string(component) == "fonts");
        if (!scenario.append) return -1;
        // Model the public nsIFile native-path contract, including assigns.
        path += path.back() == ':' ? "fonts" : "/fonts";
        return 0;
    }
    int GetNativePath(nsCString& out) {
        ++scenario.paths;
        if (!scenario.native) return -1;
        out = path;
        return 0;
    }
} greDirectory;
int NS_GetSpecialDirectory(const char* key, nsIFile** out) {
    ++scenario.lookups;
    assert(std::string(key) == NS_GRE_DIR);
    if (!scenario.lookup) return -1;
    greDirectory.path = scenario.gre;
    *out = &greDirectory;
    return 0;
}
struct gfxFontFamily {
    unsigned styles = 0, sorts = 0, checks = 0;
    void SetHasStyles(bool yes) { assert(yes); ++styles; }
    void SortAvailableFonts() { ++sorts; }
    void CheckForSimpleFamily() { ++checks; }
};
struct Families {
    std::vector<RefPtr<gfxFontFamily>> entries;
    struct Iterator {
        Families& families; size_t index = 0;
        bool Done() { return index == families.entries.size(); }
        void Next() { ++index; }
        RefPtr<gfxFontFamily>& Data() { return families.entries[index]; }
    };
    Iterator Iter() { return {*this}; }
} ;
struct gfxMorphOSFontList {
    Families mFontFamilies;
    std::vector<std::string> scans;
    void FindFontsInDir(const nsCString& path) {
        scans.push_back(path);
        // Existing helper tolerates an absent/unreadable font directory.
        if (scans.size() <= 2 || scenario.present)
            mFontFamilies.entries.push_back(std::make_shared<gfxFontFamily>());
    }
    void FindFonts();
};
'''

checks = r'''
int main() {
    for (const char* gre : {"/opt/PowerFox", "SYS:Applications/PowerFox", "PROGDIR:"}) {
        for (unsigned failure = 0; failure < 5; ++failure) {
            scenario = Scenario{};
            scenario.gre = gre;
            scenario.lookup = failure != 1;
            scenario.append = failure != 2;
            scenario.native = failure != 3;
            scenario.present = failure != 4;
            gfxMorphOSFontList fonts;
            fonts.FindFonts();
            assert(fonts.scans[0] == "MOSSYS:Fonts/_ttf");
            assert(fonts.scans[1] == "SYS:Fonts/_ttf");
#ifdef MOZ_BUNDLED_FONTS
            const bool scan = scenario.lookup && scenario.append && scenario.native;
            const std::string expected = scenario.gre +
                (scenario.gre.back() == ':' ? "fonts" : "/fonts");
            assert(scenario.lookups == 1);
            assert(scenario.appends == unsigned(scenario.lookup));
            assert(scenario.paths == unsigned(scenario.lookup && scenario.append));
            assert(fonts.scans.size() == (scan ? 3u : 2u));
            if (scan) assert(fonts.scans[2] == expected);
            assert(fonts.mFontFamilies.entries.size() ==
                   (scan && scenario.present ? 3u : 2u));
#else
            assert(!scenario.lookups && !scenario.appends && !scenario.paths);
            assert(fonts.scans.size() == 2);
            assert(fonts.mFontFamilies.entries.size() == 2);
#endif
            for (auto& family : fonts.mFontFamilies.entries)
                assert(family->styles == 1 && family->sorts == 1 && family->checks == 1);
        }
    }
    std::puts("MorphOS bundled-font FindFonts regression PASS");
}
'''

with tempfile.TemporaryDirectory(prefix="morphos-bundled-fonts-") as directory:
    cpp = Path(directory) / "test.cpp"
    binary = Path(directory) / "test"
    cpp.write_text(harness + method + checks)
    for flags in (["-DMOZ_BUNDLED_FONTS"], []):
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++14", "-Wall", "-Wextra",
                        "-Werror", *flags, str(cpp),
                        "-o", str(binary)], check=True)
        # GRE paths must be independent of the shell's current directory.
        for cwd in (root, Path(directory)):
            subprocess.run([str(binary)], check=True, cwd=cwd)
