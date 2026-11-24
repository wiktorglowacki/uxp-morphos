#!/usr/bin/env python3
"""Run actual XRE directory-selection methods with a controlled native file API."""
from pathlib import Path
import subprocess
import tempfile

source = Path(__file__).resolve().parents[3] / 'xre/nsXREDirProvider.cpp'
text = source.read_text()


def method(name):
    start = text.index('nsresult\nnsXREDirProvider::' + name + '(')
    return text[start:text.index('\n}\n', start) + 3]


methods = '\n'.join(method(name) for name in [
    'GetUserDataDirectory', 'GetUserProfilesRootDir', 'SetProfile'])
prefix = r'''
#include <cassert>
#include <map>
#include <memory>
#include <string>
#include <vector>
#define XP_MORPHOS 1
#define XP_UNIX 1
#define NS_ASSERTION(value, message) ((void)0)
#define NS_ENSURE_SUCCESS(rv, result) do { if ((rv) != 0) return (result); } while (0)
#define NS_ENSURE_TRUE(value, result) do { if (!(value)) return (result); } while (0)
#define NS_SUCCEEDED(rv) ((rv) == 0)
#define NS_FAILED(rv) ((rv) != 0)
#define NS_LITERAL_CSTRING(value) std::string(value)
using nsresult = int;
using nsACString = std::string;
const int NS_OK = 0, NS_ERROR_FAILURE = -1, NS_ERROR_FILE_ACCESS_DENIED = -2;
void* gAppData = reinterpret_cast<void*>(1);
std::map<std::string, int> entries;
std::string home, xdg;
bool readOnly = false, legacyStatFails = false, nativeExistsFails = false;
unsigned ensures = 0, homeCalls = 0;
struct nsIFile;
std::vector<std::unique_ptr<nsIFile>> files;
template<class T> struct nsCOMPtr {
    T* value = nullptr;
    nsCOMPtr() = default;
    nsCOMPtr(T* ptr) : value(ptr) {}
    T* operator->() const { return value; }
    operator T*() const { return value; }
    nsCOMPtr& operator=(T* ptr) { value = ptr; return *this; }
    void forget(T** out) { *out = value; value = nullptr; }
    void swap(T*& out) { T* previous = out; out = value; value = previous; }
};
template<class T> T** getter_AddRefs(nsCOMPtr<T>& ptr) { ptr.value = nullptr; return &ptr.value; }
struct nsIFile {
    std::string path;
    unsigned profileAppends = 0;
    explicit nsIFile(std::string value) : path(value) {}
    nsresult Clone(nsIFile** out);
    nsresult AppendNative(const nsACString& value) {
        if (path.back() != ':') path += '/';
        path += value; return NS_OK;
    }
    nsresult Exists(bool* out) {
        if (nativeExistsFails && path == "PROGDIR:Profiles/profiles.ini") return NS_ERROR_FAILURE;
        *out = entries.count(path); return NS_OK;
    }
    nsresult IsFile(bool* out) {
        if (legacyStatFails) { *out = true; return NS_ERROR_FAILURE; }
        *out = entries[path] == 2; return NS_OK;
    }
};
nsIFile* makeFile(const std::string& path) {
    files.emplace_back(new nsIFile(path)); return files.back().get();
}
nsresult nsIFile::Clone(nsIFile** out) { *out = makeFile(path); return NS_OK; }
nsresult NS_NewNativeLocalFile(const nsACString& path, bool, nsIFile** out) {
    *out = makeFile(path); return NS_OK;
}
struct nsXREDirProvider {
    nsCOMPtr<nsIFile> mProfileDir, mProfileLocalDir;
    static nsresult GetUserDataDirectory(nsIFile**, bool, const nsACString*, const nsACString*, const nsACString*);
    nsresult GetUserProfilesRootDir(nsIFile**, const nsACString*, const nsACString*, const nsACString*);
    nsresult SetProfile(nsIFile*, nsIFile*);
    static nsresult GetUserDataDirectoryHome(nsIFile** out, bool local) {
        ++homeCalls;
        if (home.empty()) return NS_ERROR_FAILURE;
        *out = makeFile(local ? (xdg.empty() ? home + "/.cache" : xdg) : home);
        return NS_OK;
    }
    static nsresult AppendProfilePath(nsIFile* file, const nsACString*, const nsACString* app,
                                      const nsACString*, bool local) {
        assert(++file->profileAppends == 1);
        file->AppendNative(app ? *app : (local ? "jazzzny/powerfox" : ".jazzzny/powerfox"));
        return NS_OK;
    }
    static nsresult EnsureDirectoryExists(nsIFile* file) {
        ++ensures;
        if (!entries.count(file->path)) {
            if (readOnly && file->path.find("PROGDIR:") == 0) return NS_ERROR_FILE_ACCESS_DENIED;
            entries[file->path] = 1;
        }
        return NS_OK;
    }
};
'''
main = r'''
void reset() {
    entries.clear(); home = "Work:Home"; xdg.clear(); readOnly = false;
    legacyStatFails = nativeExistsFails = false; ensures = homeCalls = 0;
}
nsIFile* get(bool local = false) {
    nsIFile* file = nullptr;
    assert(nsXREDirProvider::GetUserDataDirectory(&file, local, nullptr, nullptr, nullptr) == NS_OK);
    return file;
}
int main() {
    nsXREDirProvider provider;
    reset(); home.clear();
    assert(get()->path == "PROGDIR:Profiles");
    assert(get(true)->path == "PROGDIR:Profiles");
    assert(ensures == 0); // Lookup must permit explicit profiles on read-only CDs.
    nsIFile* root = nullptr;
    assert(provider.GetUserProfilesRootDir(&root, nullptr, nullptr, nullptr) == NS_OK);
    assert(root->path == "PROGDIR:Profiles" && entries[root->path] == 1);
    reset(); readOnly = true;
    assert(get()->path == "PROGDIR:Profiles" && ensures == 0);
    assert(provider.GetUserProfilesRootDir(&root, nullptr, nullptr, nullptr) == NS_ERROR_FILE_ACCESS_DENIED);
    assert(!entries.count("RAM:Profiles"));
    assert(provider.SetProfile(makeFile("Work:Chosen"), makeFile("Work:ChosenCache")) == NS_OK);
    assert(provider.mProfileDir->path == "Work:Chosen");
    assert(provider.mProfileLocalDir->path == "Work:ChosenCache");
    reset(); entries["Work:Home/.jazzzny/powerfox/profiles.ini"] = 2;
    xdg = "Work:Cache";
    assert(get()->path == "Work:Home/.jazzzny/powerfox");
    assert(get(true)->path == "Work:Cache/jazzzny/powerfox");
    assert(!entries.count("PROGDIR:Profiles"));
    reset(); entries["Work:Home/.jazzzny/powerfox/profiles.ini"] = 2;
    entries["PROGDIR:Profiles/profiles.ini"] = 2;
    assert(get()->path == "PROGDIR:Profiles" && homeCalls == 0);
    reset(); entries["Work:Home/.jazzzny/powerfox/profiles.ini"] = 1;
    assert(get()->path == "PROGDIR:Profiles"); // A directory is not a registry.
    reset(); legacyStatFails = true;
    assert(get()->path == "PROGDIR:Profiles"); // Failed stat is not genuine discovery.
    reset(); nativeExistsFails = true;
    assert(nsXREDirProvider::GetUserDataDirectory(&root, false, nullptr, nullptr, nullptr) == NS_ERROR_FAILURE);
    reset(); const nsACString otherApp("ExternalApp");
    assert(nsXREDirProvider::GetUserDataDirectory(&root, false, nullptr, &otherApp, nullptr) == NS_OK);
    assert(root->path == "Work:Home/ExternalApp");
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    cpp, binary = path / 'profiles.cpp', path / 'profiles'
    cpp.write_text(prefix + methods + main)
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror', str(cpp),
                    '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print('PASS: actual XRE native/legacy priority, deferred creation, explicit profile and external-app paths')
