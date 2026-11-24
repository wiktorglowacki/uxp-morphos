function run_test()
{
  var storage = getCacheStorage("disk");
  var lcis = [LoadContextInfo.default,
              LoadContextInfo.custom(false, { userContextId: 1 }),
              LoadContextInfo.custom(false, { userContextId: 2 }),
              LoadContextInfo.custom(false, { userContextId: 3 })];

  do_get_profile();
  if (!newCacheBackEndUsed()) {
    do_check_true(true, "This test checks only cache2 specific behavior.");
    return;
  }

  for (let visit of [() => get_cache_service().asyncVisitAllStorages(null, true),
                    () => storage.asyncVisitStorage(null, true)]) {
    let result = null;
    try {
      visit();
    } catch (error) {
      result = error.result;
    }
    do_check_eq(result, Cr.NS_ERROR_INVALID_ARG);
  }

  var mc = new MultipleCallbacks(8, function() {
    do_execute_soon(function() {
      var expectedConsumption = 8192;
      var entries = [{ uri: "http://a/", lci: lcis[0] },    // default
                     { uri: "http://b/", lci: lcis[0] },    // default
                     { uri: "http://a/", lci: lcis[1] },    // user Context 1
                     { uri: "http://b/", lci: lcis[1] },    // user Context 1
                     { uri: "http://a/", lci: lcis[2] },    // user Context 2
                     { uri: "http://b/", lci: lcis[2] },    // user Context 2
                     { uri: "http://a/", lci: lcis[3] },    // user Context 3
                     { uri: "http://b/", lci: lcis[3] }];   // user Context 3

      get_cache_service().asyncVisitAllStorages(
        // Test should store 8 entries across 4 originAttributes
        new VisitCallback(8, expectedConsumption, entries, function() {
          get_cache_service().asyncVisitAllStorages(
            // Still 8 entries expected, now don't walk them
            new VisitCallback(8, expectedConsumption, null, function() {
              finish_cache2_test();
            }),
            false
          );
        }),
        true
      );
    });
  }, true);

  function checkContext(entry, expected) {
    let actual = entry.loadContextInfo;
    do_check_eq(actual.isAnonymous, expected.isAnonymous);
    do_check_true(ChromeUtils.isOriginAttributesEqual(actual.originAttributes,
                                                     expected.originAttributes));
  }

  // Add two cache entries for each originAttributes.
  for (let i = 0 ; i < lcis.length; i++) {
    asyncOpenCacheEntry("http://a/", "disk", Ci.nsICacheStorage.OPEN_NORMALLY, lcis[i],
      new OpenCallback(NEW, "a1m", "a1d", function(entry) {
        checkContext(entry, lcis[i]);
        asyncOpenCacheEntry("http://a/", "disk", Ci.nsICacheStorage.OPEN_NORMALLY, lcis[i],
          new OpenCallback(NORMAL, "a1m", "a1d", function(entry) {
            mc.fired();
          })
        );
      })
    );

    asyncOpenCacheEntry("http://b/", "disk", Ci.nsICacheStorage.OPEN_NORMALLY, lcis[i],
      new OpenCallback(NEW, "b1m", "b1d", function(entry) {
        checkContext(entry, lcis[i]);
        asyncOpenCacheEntry("http://b/", "disk", Ci.nsICacheStorage.OPEN_NORMALLY, lcis[i],
          new OpenCallback(NORMAL, "b1m", "b1d", function(entry) {
            mc.fired();
          })
        );
      })
    );
  }

  do_test_pending();
}
