#!/usr/bin/env python3
"""Compile actual MorphOS path lookup and app directory handling with DOS mocks."""
from pathlib import Path
import subprocess
import tempfile

platform = Path(__file__).resolve().parents[2]
header = (platform / "xpcom/build/BinaryPath.h").read_text()
branch = header.index("#elif defined(XP_MORPHOS)", header.index("public:"))
start = header.index("  static nsresult Get(", branch)
end = header.index("\n  }", start) + len("\n  }")
get_method = header[start:end]
app = (platform.parent / "basilisk/app/nsBrowserApp.cpp").read_text()
start = app.index("  char *lastSlash = strrchr(exePath, XPCOM_FILE_PATH_SEPARATOR[0]);")
end = app.index("\n#ifdef XPCOM_GLUE", start)
find_parent = app[start:end]
start = app.index("    // chop XPCOM_DLL off exePath", end)
end = app.index("\n#ifdef XP_MACOSX", start)
chop_parent = app[start:end]

harness = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
using nsresult = int;
using BPTR = uintptr_t;
static const int MAXPATHLEN = 128;
static const int NS_OK = 0, NS_ERROR_FAILURE = -1;
#define XPCOM_FILE_PATH_SEPARATOR "/"
static std::string programDirectory;
static BPTR programLock;
static bool nameOK, addOK, leafOK;
static int directoryCalls, nameCalls, addCalls;
static BPTR GetProgramDir() { ++directoryCalls; return programLock; }
static const char* FilePart(const char* path) {
    if (!leafOK) return nullptr;
    const char* result = path;
    for (const char* p = path; *p; ++p)
        if (*p == ':' || *p == '/') result = p + 1;
    return result;
}
static int NameFromLock(BPTR lock, char* out, long count) {
    ++nameCalls;
    assert(lock == programLock && count == MAXPATHLEN);
    if (!nameOK || programDirectory.size() >= size_t(count)) {
        std::memcpy(out, "partial", 8);
        return 0;
    }
    std::memcpy(out, programDirectory.c_str(), programDirectory.size() + 1);
    return 1;
}
static int AddPart(char* out, const char* leaf, unsigned long count) {
    ++addCalls;
    assert(count == MAXPATHLEN);
    std::string path(out);
    if (path.back() != ':' && path.back() != '/') path += '/';
    path += leaf;
    if (!addOK || path.size() >= count) {
        std::memcpy(out, "partial", 8);
        return 0;
    }
    std::memcpy(out, path.c_str(), path.size() + 1);
    return 1;
}
// No UnLock, realpath, CWD or PATH API exists in this harness. The program
// directory lock is borrowed; lookup cannot depend on or mutate Shell state.
''' + get_method + '\nstatic nsresult AppDirectory(char* exePath) {\n' + find_parent + '\n' + chop_parent + r'''
    return NS_OK;
}
static void reset(const std::string& directory = "Work:Apps/PowerFox") {
    programDirectory = directory;
    programLock = 42;
    nameOK = addOK = leafOK = true;
    directoryCalls = nameCalls = addCalls = 0;
}
static void check(const char* argv, int expected, const std::string& path = "") {
    char guarded[MAXPATHLEN + 2];
    std::memset(guarded, 'Z', sizeof(guarded));
    assert(Get(argv, guarded + 1) == expected);
    assert(guarded[0] == 'Z' && guarded[MAXPATHLEN + 1] == 'Z');
    assert(std::string(guarded + 1) == path);
}
int main() {
    for (const char* arg : {"powerfox", "Other:Elsewhere/powerfox", "Other:powerfox"}) {
        reset();
        check(arg, NS_OK, "Work:Apps/PowerFox/powerfox");
        assert(directoryCalls == 1 && nameCalls == 1 && addCalls == 1);
    }
    reset("Work:"); check("powerfox", NS_OK, "Work:powerfox");
    reset("Work:Apps/PowerFox/"); check("powerfox", NS_OK, "Work:Apps/PowerFox/powerfox");
    reset(); check(nullptr, NS_ERROR_FAILURE); assert(directoryCalls == 0);
    reset(); check("", NS_ERROR_FAILURE); assert(directoryCalls == 0);
    reset(); check("Work:", NS_ERROR_FAILURE); assert(nameCalls == 0);
    reset(); check("Work:Apps/", NS_ERROR_FAILURE); assert(nameCalls == 0);
    reset(); programLock = 0; check("powerfox", NS_ERROR_FAILURE); assert(nameCalls == 0);
    reset(); leafOK = false; check("powerfox", NS_ERROR_FAILURE); assert(nameCalls == 0);
    reset(); nameOK = false; check("powerfox", NS_ERROR_FAILURE); assert(addCalls == 0);
    reset(); addOK = false; check("powerfox", NS_ERROR_FAILURE);
    reset(std::string(MAXPATHLEN, 'x')); check("powerfox", NS_ERROR_FAILURE); assert(addCalls == 0);
    reset("V:" + std::string(MAXPATHLEN - 4, 'x')); check("powerfox", NS_ERROR_FAILURE);
    reset(); std::string longLeaf(MAXPATHLEN, 'x'); check(longLeaf.c_str(), NS_ERROR_FAILURE);
    std::string maximum = "V:" + std::string(MAXPATHLEN - 5, 'x');
    reset(maximum); check("p", NS_OK, maximum + "/p");
    assert(maximum.size() + 2 == MAXPATHLEN - 1);
    char drawer[MAXPATHLEN] = "Work:Apps/PowerFox/powerfox";
    assert(AppDirectory(drawer) == NS_OK && std::string(drawer) == "Work:Apps/PowerFox");
    char root[MAXPATHLEN] = "Work:powerfox";
#ifdef XP_MORPHOS
    assert(AppDirectory(root) == NS_OK && std::string(root) == "Work:");
#else
    assert(AppDirectory(root) == NS_ERROR_FAILURE); // Ordinary caller unchanged.
#endif
    char invalid[MAXPATHLEN] = "powerfox";
    assert(AppDirectory(invalid) == NS_ERROR_FAILURE);
}
'''
with tempfile.TemporaryDirectory(prefix="powerfox-binary-path-") as directory:
    cpp = Path(directory) / "check.cpp"
    cpp.write_text(harness)
    for variant, flags in (("morphos", ["-DXP_MORPHOS"]), ("ordinary-caller", [])):
        executable = Path(directory) / variant
        subprocess.run(["c++", "-std=c++11", "-Wall", "-Wextra", *flags,
                        str(cpp), "-o", str(executable)], check=True)
        subprocess.run([str(executable)], check=True)
        print(variant + ": actual binary path and parent-directory methods PASS")
