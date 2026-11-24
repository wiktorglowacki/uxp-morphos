// |jit-test| --ion-offthread-compile=off
// Shell: set MORPHOS_EXPECT_JIT_TIER = 0, 1, or 2 before loading.
// Browser: inject inIon/inJit/getJitCompilerOptions from getJSTestingFunctions().
(function () {
    function check(condition, message) { if (!condition) throw new Error(message); }
    function emit(message) {
        if (typeof print === "function") print(message);
        else if (typeof dump === "function") dump(message + "\n");
    }
    var tier = typeof MORPHOS_EXPECT_JIT_TIER === "undefined" ? null : MORPHOS_EXPECT_JIT_TIER;
    var min = Number.MIN_VALUE, minNormal = Math.pow(2, -1022);
    var boundary = Math.pow(2, -968), boundaryUlp = Math.pow(2, -1020);
    var scaleUp = Math.pow(2, 1022), scaleDown = Math.pow(2, -1022);
    var rootScaleUp = Math.pow(2, 511), rootScaleDown = Math.pow(2, -511);
    // All references are cold, before any test warmup. Extreme inputs use a
    // normal scaled sqrt argument and exact powers of two to scale back.
    function reference(input) {
        if (input !== input || input < 0) return NaN;
        if (input === 0 || input === Infinity) return input;
        if (input < minNormal) return Math.sqrt(input * scaleUp) * rootScaleDown;
        if (input > scaleUp) return Math.sqrt(input * scaleDown) * rootScaleUp;
        return Math.sqrt(input);
    }
    var doubles = [
        ["min-subnormal", min, Math.pow(2, -537)],
        ["next-subnormal-2", min * 2],
        ["next-subnormal-3", min * 3],
        ["subnormal-square-4", min * 4, Math.pow(2, -536)],
        ["next-subnormal-5", min * 5],
        ["subnormal-2^-1024", Math.pow(2, -1024), Math.pow(2, -512)],
        ["subnormal-2^-1023", Math.pow(2, -1023)],
        ["decimal-subnormal", 1e-310],
        ["minimum-normal", minNormal, rootScaleDown],
        ["minimum-normal-plus-3ulp", minNormal + min * 3],
        ["minimum-normal-plus-7ulp", minNormal + min * 7],
        ["minimum-normal-plus-11ulp", minNormal + min * 11],
        ["normalization-boundary-prev", boundary - boundaryUlp / 2],
        ["normalization-boundary", boundary, Math.pow(2, -484)],
        ["normalization-boundary-next", boundary + boundaryUlp],
        ["positive-zero", 0, 0],
        ["negative-zero", -0, -0],
        ["negative-subnormal", -min, NaN],
        ["negative-one", -1, NaN],
        ["nan", NaN, NaN],
        ["positive-infinity", Infinity, Infinity],
        ["negative-infinity", -Infinity, NaN],
        ["quarter", 0.25, 0.5],
        ["one", 1, 1],
        ["two", 2],
        ["four", 4, 2],
        ["normal-2^1022", scaleUp, rootScaleUp],
        ["maximum-finite", Number.MAX_VALUE]
    ];
    var floatMin = Math.pow(2, -149), floatNormal = Math.pow(2, -126);
    var floats = [
        ["min-subnormal", floatMin],
        ["next-subnormal-2", floatMin * 2],
        ["next-subnormal-3", floatMin * 3],
        ["subnormal-square-4", floatMin * 4],
        ["maximum-subnormal", floatNormal - floatMin],
        ["minimum-normal", floatNormal],
        ["minimum-normal-plus-3ulp", floatNormal + floatMin * 3],
        ["positive-zero", 0], ["negative-zero", -0],
        ["negative-subnormal", -floatMin], ["negative-one", -1],
        ["nan", NaN], ["positive-infinity", Infinity], ["negative-infinity", -Infinity],
        ["quarter", 0.25], ["one", 1], ["two", 2], ["four", 4],
        ["maximum-finite", Math.pow(2, 128) - Math.pow(2, 104)]
    ];
    // Prepare all three reference tables before warming any tested operation.
    var suites = [];
    function prepare(name, cases, float32, powHalf) {
        var inputs = float32 ? new Float32Array(cases.length) : new Float64Array(cases.length);
        var expected = new Float64Array(cases.length), recovery = -1;
        for (var i = 0; i < cases.length; ++i) {
            inputs[i] = cases[i][1];
            var answer = float32 ? Math.fround(reference(inputs[i])) :
                         cases[i].length === 3 ? cases[i][2] : reference(inputs[i]);
            if (powHalf && (inputs[i] === -Infinity || inputs[i] === 0))
                answer = inputs[i] === -Infinity ? Infinity : 0;
            expected[i] = answer;
            if (cases[i][0] === "four") recovery = i;
        }
        check(recovery >= 0, "missing recovery control");
        suites.push({ name: name, cases: cases, inputs: inputs, expected: expected, recovery: recovery });
    }
    prepare("sqrtDouble", doubles, false, false);
    prepare("sqrtFloat32", floats, true, false);
    prepare("powHalfDouble", doubles, false, true);
    var seenIon, seenJit;
    function sqrtDouble(input, id) {
        var value = Math.sqrt(input);
        var ion = typeof inIon === "function" && inIon() === true;
        var jit = typeof inJit === "function" && inJit() === true;
        seenIon[id] = seenIon[id] || ion; seenJit[id] = seenJit[id] || jit;
        return value;
    }
    function sqrtFloat32(input, id) {
        var value = Math.fround(Math.sqrt(Math.fround(input)));
        var ion = typeof inIon === "function" && inIon() === true;
        var jit = typeof inJit === "function" && inJit() === true;
        seenIon[id] = seenIon[id] || ion; seenJit[id] = seenJit[id] || jit;
        return value;
    }
    function powHalfDouble(input, id) {
        var value = Math.pow(input, 0.5);
        var ion = typeof inIon === "function" && inIon() === true;
        var jit = typeof inJit === "function" && inJit() === true;
        seenIon[id] = seenIon[id] || ion; seenJit[id] = seenJit[id] || jit;
        return value;
    }
    function sameNumber(actual, answer) {
        return answer !== answer ? actual !== actual :
               actual === answer && (answer !== 0 || 1 / actual === 1 / answer);
    }
    function describe(value) {
        return value === 0 ? (1 / value < 0 ? "-0" : "+0") : String(value);
    }
    var operations = [sqrtDouble, sqrtFloat32, powHalfDouble];
    var totalFailedCases = 0, totalRecoveryFailures = 0;
    for (var suiteId = 0; suiteId < suites.length; ++suiteId) {
        var suite = suites[suiteId], cases = suite.cases, inputs = suite.inputs;
        seenIon = []; seenJit = [];
        var firstFailure = [], failureCalls = [], last = [];
        for (var i = 0; i < cases.length; ++i) {
            seenIon[i] = false; seenJit[i] = false; firstFailure[i] = null;
            failureCalls[i] = 0; last[i] = NaN;
        }
        var operation = operations[suiteId], recoveryFailures = 0;
        // Retain failures until every dynamic typed-array input reaches its
        // tier. sqrt(4)/pow(4,.5) follows every input to check normal recovery.
        for (var iteration = 0; iteration < 60000; ++iteration) {
            var id = iteration % inputs.length;
            var actual = operation(inputs[id], id), answer = suite.expected[id];
            last[id] = actual;
            if (!sameNumber(actual, answer)) {
                ++failureCalls[id];
                if (firstFailure[id] === null)
                    firstFailure[id] = { iteration: iteration, actual: describe(actual),
                        expected: describe(answer), ionSeen: seenIon[id], jitSeen: seenJit[id] };
            }
            if (operation(inputs[suite.recovery], suite.recovery) !== 2) ++recoveryFailures;
        }
        var failedCases = 0;
        for (var index = 0; index < cases.length; ++index) {
            if (failureCalls[index]) ++failedCases;
            emit("MORPHOS_SQRT_CASE " + JSON.stringify({ operation: suite.name, name: cases[index][0],
                input: describe(inputs[index]), expected: describe(suite.expected[index]),
                final: describe(last[index]), failures: failureCalls[index],
                firstFailure: firstFailure[index], ion: seenIon[index], jit: seenJit[index] }));
        }
        emit("MORPHOS_SQRT_SUMMARY " + JSON.stringify({ operation: suite.name, tier: tier,
            cases: cases.length, failedCases: failedCases, normalRecoveryFailures: recoveryFailures,
            tinyIon: seenIon[0], tinyJit: seenJit[0] }));
        if (tier !== null) {
            check(tier === 0 || tier === 1 || tier === 2, "expected tier");
            var options = getJitCompilerOptions();
            check(options["baseline.enable"] === (tier >= 1 ? 1 : 0), "Baseline option");
            check(options["ion.enable"] === (tier === 2 ? 1 : 0), "Ion option");
            for (var index = 0; index < cases.length; ++index) {
                check(seenIon[index] === (tier === 2), "Ion reachability: " + suite.name + "/" + cases[index][0]);
                check(seenJit[index] === (tier >= 1), "JIT reachability: " + suite.name + "/" + cases[index][0]);
            }
        }
        totalFailedCases += failedCases; totalRecoveryFailures += recoveryFailures;
    }
    check(!totalFailedCases && !totalRecoveryFailures, "sqrt mismatches: cases=" + totalFailedCases +
          " normalRecoveryFailures=" + totalRecoveryFailures);
    emit("MORPHOS_SQRT_TINY_PASS tier=" + tier);
})();
