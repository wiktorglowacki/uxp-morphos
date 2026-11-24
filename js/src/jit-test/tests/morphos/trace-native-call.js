// |jit-test| --ion-offthread-compile=off
// Shell regression, not a benchmark: run with Ion enabled and off-thread compilation disabled.
// assertEq/gc have null JitInfo; the source route is documented in native-call-source.json.
(function () {
    if (inIon() === "Ion is disabled.") {
        print("TRACE_NATIVE_CALL_SKIP ion disabled");
        return;
    }
    var good = 0, beforeThrow = false, gcs = 0, gcResumedInIon = 0;
    function make(v) { return {value: v, roots: ["alive", v, {tag: "retained"}]}; }
    var value = make(17), wrong = make(18);
    function checkCall(actual, wanted) {
        var ion = inIon() === true;
        beforeThrow = ion;
        assertEq(actual, wanted, "expected-native-error");
        if (ion && inIon() === true)
            good++;
        return actual;
    }
    for (var i = 0; i < 30000; i++)
        assertEq(checkCall(value, value), value);
    assertEq(good > 0, true, "native success must enter and return in Ion");

    var caught = false, nativeExceptionsFromIon = 0;
    // Exercise both caller branches early, then require an exception with actual Ion entry.
    for (var j = 0; j < 30000; j++) {
        try {
            checkCall(value, (j % 2048) === 0 ? wrong : value);
        } catch (e) {
            caught = true;
            if (beforeThrow)
                nativeExceptionsFromIon++;
            assertEq(String(e).indexOf("expected-native-error") >= 0, true);
        }
    }
    assertEq(caught, true);
    assertEq(nativeExceptionsFromIon > 0, true, "native error must be entered from Ion");

    function collect(v, collectNow) {
        // This allocation is fresh inside the tested frame; the caller holds no reference.
        var root = {value: v, roots: ["alive-" + v, v, {tag: "retained-" + v}]};
        // Opaque native identity use prevents scalar replacement of the root graph.
        assertEq(root, root);
        var ion = inIon() === true;
        if (collectNow) {
            var result = gc();
            assertEq(typeof result, "string");
            if (ion) {
                gcs++;
                if (inIon() === true)
                    gcResumedInIon++;
            }
        }
        // Actual live locals must survive the native safepoint and full collection.
        assertEq(root.roots[0], "alive-" + v);
        assertEq(root.roots[1], v);
        assertEq(root.roots[2].tag, "retained-" + v);
        return root.value;
    }
    // Both branch outcomes execute before normal Ion warmup; only fifteen full GCs.
    for (var k = 0; k < 30000; k++)
        assertEq(collect(k, (k % 2048) === 0), k);
    assertEq(gcs > 0, true, "full GC native must be entered from Ion");
    // GC may legitimately invalidate Ion code; only entry is mandatory for that case.
    print(JSON.stringify({kind: "native-call", pass: true, successInIon: good,
        exceptionBeforeNativeInIon: nativeExceptionsFromIon > 0, nativeExceptionCaught: caught,
        nativeExceptionsFromIon: nativeExceptionsFromIon,
        GCNativeFromIon: gcs, GCResumedInIon: gcResumedInIon,
        rootsRetained: true, callerRetainsGCObject: false,
        nativeSource: "assertEq/gc: null JitInfo, source-inferred known-native LCallNative route",
        machineCodeCoverageObserved: false}));
    print("TRACE_NATIVE_CALL_DONE");
})();
