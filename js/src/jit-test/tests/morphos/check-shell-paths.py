#!/usr/bin/env python3
"""Exercise the production shell path resolver with native and Unix paths."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[3] / 'shell/OSObject.cpp').read_text()
absolute = source[source.index('static bool\nIsAbsolutePath('):source.index('/*\n * Resolve a')]
resolve = source[source.index('JSString*\nResolvePath('):source.index('\nJSObject*\nFileAsTypedArray(')]
prelude = r'''
#include <cassert>
#include <cstring>
#include <libgen.h>
#include <string>
#define PATH_MAX 256
using JSString = std::string;
using HandleString = JSString*;
struct JSContext {};
static const char* scriptName = "XFER:repair32/wrapper.js";
static const char* workingDirectory = "Ram Disk:";
namespace JS {
struct AutoFilename { const char* get() { return scriptName; } };
}
static bool DescribeScriptedCaller(JSContext*, JS::AutoFilename*) { return true; }
static JSString* JS_NewStringCopyZ(JSContext*, const char* s) { return new JSString(s); }
struct JSAutoByteString {
    const char* s;
    JSAutoByteString(JSContext*, JSString* str) : s(str->c_str()) {}
    const char* ptr() const { return s; }
    explicit operator bool() const { return true; }
};
static char* test_getcwd(char* buffer, size_t size) {
    assert(strlen(workingDirectory) < size);
    return strcpy(buffer, workingDirectory);
}
#define getcwd test_getcwd
enum PathResolutionMode { RootRelative, ScriptRelative };
static const char PathSeparator = '/';
'''
main = r'''
static bool isAbsolute(const char* p) {
    JSString str(p);
    return IsAbsolutePath(JSAutoByteString(nullptr, &str));
}
static std::string resolve(const char* p, PathResolutionMode mode) {
    JSString str(p);
    JSString* result = ResolvePath(nullptr, &str, mode);
    assert(result);
    std::string value(*result);
    if (result != &str) delete result;
    return value;
}
int main() {
    assert(isAbsolute("/tmp/script.js"));
    assert(!isAbsolute("script.js"));
    assert(!isAbsolute(":script.js"));
    assert(!isAbsolute("directory/assign:script.js"));
#ifdef XP_MORPHOS
    assert(isAbsolute("XFER:repair32/abi-regressions.js"));
    assert(isAbsolute("Ram Disk:"));
    assert(resolve("XFER:repair32/abi-regressions.js", RootRelative) ==
           "XFER:repair32/abi-regressions.js");
    assert(resolve("child.js", RootRelative) == "Ram Disk:child.js");
    assert(resolve("child.js", ScriptRelative) == "XFER:repair32/child.js");
    scriptName = "XFER:wrapper.js";
    assert(resolve("child.js", ScriptRelative) == "XFER:child.js");
#else
    assert(!isAbsolute("XFER:repair32/abi-regressions.js"));
    workingDirectory = "/tmp";
    scriptName = "/scripts/wrapper.js";
    assert(resolve("child.js", RootRelative) == "/tmp/child.js");
    assert(resolve("child.js", ScriptRelative) == "/scripts/child.js");
#endif
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    code = path / 'paths.cpp'
    code.write_text(prelude + absolute + resolve + main)
    for morphos in (False, True):
        command = ['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror']
        if morphos:
            command.append('-DXP_MORPHOS')
        subprocess.run(command + [str(code), '-o', str(path / 'paths')], check=True)
        subprocess.run([str(path / 'paths')], check=True)
print('PASS: MorphOS native absolute/root paths and Unix shell resolution')
