/**
 * Any copyright is dedicated to the Public Domain.
 * http://creativecommons.org/publicdomain/zero/1.0/
 */

// Bug 1298329 (persist() / persisted() in the quota manager) and bug 1372116
// (persist() on a new origin after temporary storage was initialized).
// From Firefox 56's test_persist.js; the origin is initialized through
// IndexedDB and the metadata file is read with a binary stream.

var testGenerator = testSteps();

function* testSteps()
{
  const origin = {
    url: "http://default.test.persist",
    path: "storage/default/http+++default.test.persist",
    persistence: "default"
  };
  const lateOrigin = {
    url: "http://late.test.persist",
    path: "storage/default/http+++late.test.persist"
  };

  let principal = getPrincipal(origin.url);

  info("Persisting an uninitialized origin");

  // Origin directory doesn't exist yet, so only check the result for
  // persisted().
  let request = persisted(principal, continueToNextStepSync);
  yield undefined;

  ok(request.resultCode === NS_OK, "Persisted() succeeded");
  ok(request.result === false, "The origin is not persisted");

  info("Verifying persist() does update the metadata");

  request = persist(principal, continueToNextStepSync);
  yield undefined;

  ok(request.resultCode === NS_OK, "Persist() succeeded");

  let originDir = getRelativeFile(origin.path);
  ok(originDir.exists(), "Origin directory does exist");

  let originPersisted = getPersistedFromMetadataFile(originDir);
  ok(originPersisted, "The origin is persisted");

  info("Verifying persisted()");

  request = persisted(principal, continueToNextStepSync);
  yield undefined;

  ok(request.resultCode === NS_OK, "Persisted() succeeded");
  ok(request.result === originPersisted, "Persisted() concurs with metadata");

  info("Clearing the origin");

  // Clear the origin since we'll test the same directory again under different
  // circumstances.
  clearOrigin(principal, origin.persistence, continueToNextStepSync);
  yield undefined;

  ok(!originDir.exists(), "Origin directory is gone");

  info("Persisting an already initialized origin");

  initOrigin(principal, continueToNextStepSync);
  yield undefined;

  originPersisted = getPersistedFromMetadataFile(originDir);
  ok(!originPersisted, "The origin isn't persisted after clearing");

  info("Verifying persisted()");

  request = persisted(principal, continueToNextStepSync);
  yield undefined;

  ok(request.resultCode === NS_OK, "Persisted() succeeded");
  ok(request.result === originPersisted, "Persisted() concurs with metadata");

  info("Verifying persist() does update the metadata");

  request = persist(principal, continueToNextStepSync);
  yield undefined;

  ok(request.resultCode === NS_OK, "Persist() succeeded");

  originPersisted = getPersistedFromMetadataFile(originDir);
  ok(originPersisted, "The origin is persisted");

  info("Verifying persisted()");

  request = persisted(principal, continueToNextStepSync);
  yield undefined;

  ok(request.resultCode === NS_OK, "Persisted() succeeded");
  ok(request.result === originPersisted, "Persisted() concurs with metadata");

  info("Persisting a new origin after temporary storage was initialized");

  // Bug 1372116: the origin must get its OriginInfo from persist(), or the
  // database below is opened for an origin whose usage is not tracked.
  let latePrincipal = getPrincipal(lateOrigin.url);

  request = persist(latePrincipal, continueToNextStepSync);
  yield undefined;

  ok(request.resultCode === NS_OK, "Persist() succeeded");
  ok(getPersistedFromMetadataFile(getRelativeFile(lateOrigin.path)),
     "The late origin is persisted on disk");

  request = persisted(latePrincipal, continueToNextStepSync);
  yield undefined;

  ok(request.resultCode === NS_OK, "Persisted() succeeded");
  ok(request.result === true, "The late origin is persisted in memory");

  initOrigin(latePrincipal, continueToNextStepSync);
  yield undefined;

  ok(getPersistedFromMetadataFile(getRelativeFile(lateOrigin.path)),
     "Using the late origin keeps it persisted");

  finishTest();
}
