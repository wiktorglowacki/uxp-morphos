function runPersistentProfileTest() {
  var Cc = Components.classes, Ci = Components.interfaces;
  Components.utils.import("resource://gre/modules/Services.jsm");
  var connection = null, checks = 0, generation = 0;
  function option(name, fallback) {
    var match = new RegExp("(?:^|[?&])" + name + "=([^&]*)").exec(document.location.search);
    return match ? decodeURIComponent(match[1]) : fallback;
  }
  function check(condition, label) {
    ++checks;
    if (!condition) throw new Error(label);
  }
  function file(path) {
    var result = Cc["@mozilla.org/file/local;1"].createInstance(Ci.nsIFile);
    result.initWithPath(path);
    return result;
  }
  function child(parent, leaf) { var result = parent.clone(); result.append(leaf); return result; }
  function same(left, right) {
    left = left.clone(); right = right.clone(); left.normalize(); right.normalize();
    return left.equals(right);
  }
  function log(kind, detail) {
    dump("MORPHOS-PERSISTENT-PROFILE " + kind + " " + JSON.stringify(detail) + "\n");
  }
  try {
    var profile = Services.dirsvc.get("ProfD", Ci.nsIFile);
    var local = Services.dirsvc.get("ProfLD", Ci.nsIFile);
    var appData = Services.dirsvc.get("UAppData", Ci.nsIFile);
    var mode = option("mode", "default");
    check(profile.isDirectory() && local.isDirectory(), "selected profile directories exist");
    if (mode === "default") {
      var nativeRoot = file("PROGDIR:Profiles");
      check(same(appData, nativeRoot), "default registry root is PROGDIR:Profiles");
      check(same(profile.parent, nativeRoot), "default profile is a direct native-root child");
      check(same(local, profile), "default cache profile stays with persistent profile");
      check(same(Services.dirsvc.get("DefProfRt", Ci.nsIFile), nativeRoot), "profile root has no repeated Profiles component");
      check(child(nativeRoot, "profiles.ini").isFile(), "native profiles.ini exists");
    } else {
      check(mode === "explicit" || mode === "legacy", "known path test mode");
      var expectedPath = option("path", "");
      check(!!expectedPath && same(profile, file(expectedPath)), "explicit or registered legacy profile remains selected");
      if (mode === "explicit") check(same(local, profile), "explicit profile keeps its own local/cache directory");
    }
    var prefs = child(profile, "prefs.js");
    check(same(Services.dirsvc.get("PrefF", Ci.nsIFile), prefs), "prefs.js follows selected profile");
    var database = child(profile, "morphos-profile-persistence.sqlite");
    var uri = Services.io.newFileURI(database).QueryInterface(Ci.nsIFileURL);
    check(/^file:\/\/\//.test(uri.spec), "native database has an absolute file URI");
    check(uri.file.path === database.path, "native file URI round trips before creation");
    var storage = Cc["@mozilla.org/storage/service;1"].getService(Ci.mozIStorageService);
    connection = storage.openDatabaseWithFileURL(uri);
    connection.executeSimpleSQL("CREATE TABLE IF NOT EXISTS state (id INTEGER PRIMARY KEY, generation INTEGER NOT NULL, profile_path TEXT NOT NULL)");
    var statement = connection.createStatement("SELECT generation, profile_path FROM state WHERE id=1");
    var previous = 0;
    try {
      if (statement.executeStep()) {
        previous = statement.getInt32(0);
        check(statement.getUTF8String(1) === profile.path, "database was reopened in the same profile");
      }
    } finally { statement.finalize(); }
    var prefGeneration = 0;
    try { prefGeneration = Services.prefs.getIntPref("morphos.profileprobe.generation"); } catch (ignored) {}
    check(prefGeneration === previous, "preference and SQLite generation agree after process restart");
    generation = previous + 1;
    check(generation === Number(option("expect", "1")), "expected persisted generation");
    statement = connection.createStatement("INSERT OR REPLACE INTO state (id, generation, profile_path) VALUES (1, :generation, :path)");
    try { statement.params.generation = generation; statement.params.path = profile.path; statement.execute(); }
    finally { statement.finalize(); }
    connection.close(); connection = storage.openDatabaseWithFileURL(uri);
    statement = connection.createStatement("SELECT generation FROM state WHERE id=1");
    try { check(statement.executeStep() && statement.getInt32(0) === generation, "SQLite file URI close/reopen retains committed value"); }
    finally { statement.finalize(); }
    connection.close(); connection = null;
    Services.prefs.setIntPref("morphos.profileprobe.generation", generation);
    Services.prefs.savePrefFile(null);
    check(prefs.isFile() && database.isFile(), "preference and database are real files in selected profile");
    check(same(uri.file, database), "existing native database file URI round trips");
    log("PASS", {mode:mode, generation:generation, checks:checks, profile:profile.path,
                 local:local.path, appData:appData.path, databaseURI:uri.spec});
    document.title = "MORPHOS-PERSISTENT-PROFILE:PASS";
  } catch (error) {
    log("FAIL", {checks:checks, generation:generation, name:error.name, message:String(error), stack:error.stack || ""});
    document.title = "MORPHOS-PERSISTENT-PROFILE:FAIL";
  } finally {
    if (connection) { try { connection.close(); } catch (ignored) {} }
    document.getElementById("result").setAttribute("value", document.title);
    if (option("quit", "0") === "1") {
      window.setTimeout(function() { Services.startup.quit(Ci.nsIAppStartup.eAttemptQuit); }, 500);
    }
  }
}
