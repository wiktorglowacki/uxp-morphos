#!/usr/bin/env python3
"""Exercise production Places RNG and startup code, including a cold DB worker."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

places = Path(__file__).resolve().parents[2]


def function(source, name):
    start = source.index(name)
    brace = source.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


random = function((places / "Helpers.cpp").read_text(), "GenerateRandomBytes(")
database = function((places / "Database.cpp").read_text(), "Database::Init()")
startup = database[database.index("{") + 1:
                   database.index("// Init the database file")]
legacy_random = re.sub(r"#if defined\(XP_MORPHOS\).*?#elif defined\(XP_WIN\)",
                       "#if defined(XP_WIN)", random, count=1, flags=re.S)
legacy_startup = re.sub(r"#ifdef XP_MORPHOS.*?#endif", "", startup,
                        count=1, flags=re.S)

harness = r'''
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <thread>
using nsresult = int;
const int NS_OK = 0, NS_ERROR_FAILURE = -1, NS_ERROR_UNEXPECTED = -2;
const int NS_ERROR_NOT_AVAILABLE = -3, NS_ERROR_NOT_SAME_THREAD = -4;
#define NS_ENSURE_SUCCESS(rv, error) do { if ((rv) < 0) return error; } while (0)
#define NS_ENSURE_TRUE(value, error) do { if (!(value)) return error; } while (0)
#define NS_ENSURE_STATE(value) NS_ENSURE_TRUE(value, NS_ERROR_UNEXPECTED)
#define NS_ENSURE_ARG_MAX(value, maximum) assert((value) <= (maximum))
#define MOZ_ASSERT(value) assert(value)
#define MOZ_STORAGE_SERVICE_CONTRACTID "storage"
static const std::thread::id mainThread = std::this_thread::get_id();
bool NS_IsMainThread() { return std::this_thread::get_id() == mainThread; }
static bool constructed, nullService, nullBytes, storageReady;
static unsigned factories, frees, opens;
static nsresult lookupResult = NS_OK, randomResult = NS_OK;
static void* allocation;
struct mozIStorageService {};
struct nsIRandomGenerator {
  nsresult GenerateRandomBytes(uint32_t size, uint8_t** result) {
    assert(size == 9);
    *result = nullptr;
    if (randomResult < 0 || nullBytes) return randomResult;
    allocation = *result = static_cast<uint8_t*>(malloc(size));
    memset(*result, 0x5a, size);
    return NS_OK;
  }
};
struct ServiceRequest { const char* name; nsresult* result; };
ServiceRequest do_GetService(const char* name, nsresult* result = nullptr) {
  return {name, result};
}
void* service(ServiceRequest request) {
  static mozIStorageService storage;
  static nsIRandomGenerator random;
  if (!strcmp(request.name, MOZ_STORAGE_SERVICE_CONTRACTID)) {
    storageReady = true;
    return &storage;
  }
  assert(!strcmp(request.name, "@mozilla.org/security/random-generator;1"));
  nsresult result = lookupResult;
  if (!constructed && result == NS_OK && !nullService) {
    assert(storageReady);
    if (!NS_IsMainThread()) result = NS_ERROR_NOT_SAME_THREAD;
    else { constructed = true; ++factories; }
  }
  if (request.result) *request.result = result;
  return result < 0 || nullService ? nullptr : &random;
}
template<typename T> class nsCOMPtr {
  T* value;
public:
  nsCOMPtr(ServiceRequest request) : value(static_cast<T*>(service(request))) {}
  explicit operator bool() const { return value != nullptr; }
  T* operator->() const { return value; }
};
struct PRFileDesc {};
enum { PR_RDONLY };
PRFileDesc* PR_Open(const char*, int, int) { ++opens; return nullptr; }
int32_t PR_Read(PRFileDesc*, void*, uint32_t) { return -1; }
int PR_Close(PRFileDesc*) { return 0; }
void checked_free(void* value) {
  assert(value && value == allocation);
  ++frees;
  free(value);
  allocation = nullptr;
}
#define free checked_free
nsresult RANDOM_FUNCTION
#undef free
nsresult beforeDatabaseOpen() { STARTUP_CODE return NS_OK; }
int main() {
  assert(beforeDatabaseOpen() == NS_OK);
  uint8_t out[9];
  memset(out, 0xcc, sizeof(out));
  nsresult workerResult;
  // No main-thread GUID request: the first real RNG use is on the DB worker.
  std::thread worker([&] { workerResult = GenerateRandomBytes(9, out); });
  worker.join();
  if (workerResult != NS_OK) return 41;
  assert(factories == 1 && frees == 1 && !opens && !allocation);
  for (auto byte : out) assert(byte == 0x5a);
  memset(out, 0xcc, sizeof(out));
  randomResult = NS_ERROR_NOT_AVAILABLE;
  assert(GenerateRandomBytes(9, out) == NS_ERROR_NOT_AVAILABLE);
  for (auto byte : out) assert(byte == 0xcc);
  randomResult = NS_OK;
  nullBytes = true;
  assert(GenerateRandomBytes(9, out) == NS_ERROR_FAILURE);
  for (auto byte : out) assert(byte == 0xcc);
  nullBytes = false;
  lookupResult = NS_ERROR_NOT_AVAILABLE;
  assert(beforeDatabaseOpen() == NS_ERROR_NOT_AVAILABLE);
  assert(GenerateRandomBytes(9, out) == NS_ERROR_NOT_AVAILABLE);
  lookupResult = NS_OK;
  nullService = true;
  assert(beforeDatabaseOpen() == NS_ERROR_FAILURE);
  assert(GenerateRandomBytes(9, out) == NS_ERROR_FAILURE);
  assert(frees == 1 && !opens && !allocation);
}
'''

with tempfile.TemporaryDirectory(prefix="places-guid-") as directory:
    cpp, binary = Path(directory) / "check.cpp", Path(directory) / "check"
    for name, rng, init, expected in [
        ("repaired", random, startup, 0),
        ("old /dev/urandom control", legacy_random, startup, 41),
        ("missing main-thread startup control", random, legacy_startup, 41),
    ]:
        cpp.write_text(harness.replace("RANDOM_FUNCTION", rng)
                       .replace("STARTUP_CODE", init))
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++14", "-pthread",
                        "-Wall", "-Wextra", "-Werror", "-DXP_MORPHOS", "-DXP_UNIX",
                        str(cpp), "-o", str(binary)], check=True)
        result = subprocess.run([str(binary)], check=False)
        assert result.returncode == expected, (name, result.returncode)
        print("PASS:", name)
