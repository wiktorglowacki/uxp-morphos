#!/usr/bin/env python3
"""Exercise the production SQLite URI parser and MorphOS VFS path conversion.

An optional amalgamation path allows the same checks against an older revision.
Native-looking volume directories stand in for MorphOS DOS paths on the host;
the browser IndexedDB fixture separately checks actual native file operations.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

source = (Path(sys.argv[1]) if len(sys.argv) > 1 else
          Path(__file__).resolve().parents[2] / "src/sqlite3.c")
harness = r'''
#define XP_MORPHOS 1
#define SQLITE_THREADSAFE 0
#define SQLITE_OMIT_LOAD_EXTENSION 1
#include "SOURCE"

static void check(int condition, const char* message) {
  if (!condition) { fprintf(stderr, "FAIL %s\n", message); exit(1); }
}
static char* nativeCwd(char* out, size_t count) {
  check(count >= sizeof("Ram Disk:"), "cwd buffer fits native volume");
  return strcpy(out, "Ram Disk:");
}
static void path(sqlite3_vfs* vfs, const char* input, const char* expected) {
  char out[512];
  check(vfs->xFullPathname(vfs, input, sizeof(out), out) == SQLITE_OK,
        "full pathname succeeds");
  if (strcmp(out, expected)) {
    fprintf(stderr, "FAIL %s -> %s; expected %s\n", input, out, expected);
    exit(1);
  }
  memset(out, 0x5a, sizeof(out));
  check(vfs->xFullPathname(vfs, input, strlen(expected), out) == SQLITE_CANTOPEN,
        "undersized path buffer is rejected");
  check(out[strlen(expected)] == 0x5a, "path conversion respects buffer bounds");
}
static void database(const char* input, const char* filename) {
  sqlite3* db = 0;
  int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_URI;
  check(sqlite3_open_v2(input, &db, flags, 0) == SQLITE_OK,
        "database opens at the native path");
  check(!strcmp(sqlite3_db_filename(db, "main"), filename),
        "pager retains the native filename");
  check(sqlite3_exec(db, "CREATE TABLE t(value); INSERT INTO t VALUES(42)",
                     0, 0, 0) == SQLITE_OK, "database is writable");
  if (!strncmp(input, "file:", 5)) {
    const char* name = sqlite3_db_filename(db, "main");
    check(!strcmp(sqlite3_uri_parameter(name, "persistenceType"), "persistent") &&
          !strcmp(sqlite3_uri_parameter(name, "group"), "chrome") &&
          !strcmp(sqlite3_uri_parameter(name, "origin"), "chrome") &&
          !strcmp(sqlite3_uri_parameter(name, "cache"), "private"),
          "quota metadata and private-cache URI options survive conversion");
  }
  check(sqlite3_close(db) == SQLITE_OK, "database closes");
}
int main(void) {
  sqlite3_vfs* vfs;
  sqlite3* db = 0;
  char boundary[sizeof("RAM:db")];
  char *parsed = 0, *error = 0;
  unsigned flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_URI;
  const char* uri = "file:///RAM:profile/a%20b%23c%3fd.sqlite?"
                    "persistenceType=persistent&group=chrome&origin=chrome&cache=private";
  check(sqlite3_initialize() == SQLITE_OK, "SQLite initializes");
  vfs = sqlite3_vfs_find(0);
  check(vfs && vfs->xSetSystemCall(vfs, "getcwd", (sqlite3_syscall_ptr)nativeCwd)
        == SQLITE_OK, "native cwd syscall is installed");
  check(sqlite3ParseUri(0, uri, &flags, &vfs, &parsed, &error) == SQLITE_OK,
        "actual SQLite URI parser accepts local file URL");
  check(!strcmp(parsed, "/RAM:profile/a b#c?d.sqlite"),
        "URI parser leaves one slash and decodes the filename");
  path(vfs, parsed, "RAM:profile/a b#c?d.sqlite");
  sqlite3_free_filename(parsed);
  check(vfs->xFullPathname(vfs, "/RAM:db", sizeof(boundary), boundary)
        == SQLITE_OK && !strcmp(boundary, "RAM:db"),
        "exactly fitting URI volume path succeeds");
  path(vfs, "RAM:profile/native.sqlite", "RAM:profile/native.sqlite");
  path(vfs, "/Ram Disk:profile/db.sqlite", "Ram Disk:profile/db.sqlite");
  path(vfs, "SYS:", "SYS:");
  path(vfs, "relative.sqlite", "Ram Disk:relative.sqlite");
  path(vfs, "dir/file:name", "Ram Disk:dir/file:name");
  path(vfs, "//RAM:profile/db.sqlite", "Ram Disk://RAM:profile/db.sqlite");
  path(vfs, "/dir/file:name", "Ram Disk:/dir/file:name");
  check(mkdir("RAM:profile", 0700) == 0, "host volume directory is created");
  database("RAM:profile/native.sqlite", "RAM:profile/native.sqlite");
  database(uri, "RAM:profile/a b#c?d.sqlite");
  check(sqlite3_open_v2("file:///RAM:profile/a%20b%23c%3fd.sqlite?mode=ro",
                       &db, flags, 0) == SQLITE_OK,
        "read-only URI reopens the same database");
  check(sqlite3_exec(db, "INSERT INTO t VALUES(7)", 0, 0, 0) == SQLITE_READONLY,
        "URI access-mode restriction remains effective");
  check(sqlite3_close(db) == SQLITE_OK, "read-only database closes");
  check(sqlite3_open_v2("file://remote/RAM:profile/native.sqlite", &db, flags, 0)
        == SQLITE_ERROR, "nonlocal URI authority remains rejected");
  sqlite3_close(db);
  puts("MorphOS SQLite native file URI regression PASS");
}
'''.replace("SOURCE", source.resolve().as_posix())

with tempfile.TemporaryDirectory(prefix="morphos-sqlite-uri-") as directory:
    c = Path(directory) / "test.c"
    binary = Path(directory) / "test"
    c.write_text(harness)
    subprocess.run([os.environ.get("CC", "cc"), "-std=c99", "-O0",
                    "-Wno-discarded-qualifiers", str(c), "-lm", "-o", str(binary)],
                   check=True)
    subprocess.run([str(binary)], cwd=directory, check=True)
