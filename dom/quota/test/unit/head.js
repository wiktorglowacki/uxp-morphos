/**
 * Any copyright is dedicated to the Public Domain.
 * http://creativecommons.org/publicdomain/zero/1.0/
 */

// Reduced from Firefox 56's dom/quota/test/unit/head.js to what
// test_persist.js uses.

const { classes: Cc, interfaces: Ci, utils: Cu, results: Cr } = Components;

const NS_OK = Cr.NS_OK;

function ok(cond, msg)
{
  do_check_true(!!cond, Components.stack.caller);
}

function info(name)
{
  do_print(name);
}

function run_test()
{
  do_get_profile();

  Cc["@mozilla.org/preferences-service;1"].getService(Ci.nsIPrefBranch)
    .setBoolPref("dom.quotaManager.testing", true);

  Cu.importGlobalProperties(["indexedDB"]);

  do_test_pending();
  testGenerator.next();
}

function finishTest()
{
  Cc["@mozilla.org/preferences-service;1"].getService(Ci.nsIPrefBranch)
    .clearUserPref("dom.quotaManager.testing");

  do_execute_soon(function() {
    do_test_finished();
  });
}

function continueToNextStepSync()
{
  testGenerator.next();
}

function getQuotaManager()
{
  return Cc["@mozilla.org/dom/quota-manager-service;1"]
           .getService(Ci.nsIQuotaManagerService);
}

function clearOrigin(principal, persistence, callback)
{
  let request =
    getQuotaManager().clearStoragesForPrincipal(principal, persistence);
  request.callback = callback;

  return request;
}

function persist(principal, callback)
{
  let request = getQuotaManager().persist(principal);
  request.callback = callback;

  return request;
}

function persisted(principal, callback)
{
  let request = getQuotaManager().persisted(principal);
  request.callback = callback;

  return request;
}

// Initializes the origin in the default repository (this tree has no
// nsIQuotaManagerService.initStoragesForPrincipal): opens and closes an
// IndexedDB database of the principal.
function initOrigin(principal, callback)
{
  let request = indexedDB.openForPrincipal(principal, "persist-test",
                                           { version: 1, storage: "default" });
  request.onerror = function(event) {
    ok(false, "IndexedDB open failed: " + event.target.error.name);
    callback();
  };
  request.onsuccess = function(event) {
    event.target.result.close();
    callback();
  };
}

// Given a "/"-delimited path relative to the profile directory,
// return an nsIFile representing the path.
function getRelativeFile(relativePath)
{
  let file = Cc["@mozilla.org/file/directory_service;1"]
               .getService(Ci.nsIProperties).get("ProfD", Ci.nsIFile);
  relativePath.split('/').forEach(function(component) {
    file.append(component);
  });

  return file;
}

// The persisted state is the 9th byte of .metadata-v2 (after the 64-bit
// big-endian timestamp), whatever the byte order of the machine.
function getPersistedFromMetadataFile(originDir)
{
  let file = originDir.clone();
  file.append(".metadata-v2");

  let fstream = Cc["@mozilla.org/network/file-input-stream;1"]
                  .createInstance(Ci.nsIFileInputStream);
  fstream.init(file, -1, 0, 0);
  let bstream = Cc["@mozilla.org/binaryinputstream;1"]
                  .createInstance(Ci.nsIBinaryInputStream);
  bstream.setInputStream(fstream);
  let bytes = bstream.readByteArray(9);
  bstream.close();

  ok(bytes[8] === 0 || bytes[8] === 1, "The persisted byte is 0 or 1");
  return !!bytes[8];
}

function getPrincipal(url)
{
  let uri = Cc["@mozilla.org/network/io-service;1"]
              .getService(Ci.nsIIOService)
              .newURI(url, null, null);
  let ssm = Cc["@mozilla.org/scriptsecuritymanager;1"]
              .getService(Ci.nsIScriptSecurityManager);
  return ssm.createCodebasePrincipal(uri, {});
}
