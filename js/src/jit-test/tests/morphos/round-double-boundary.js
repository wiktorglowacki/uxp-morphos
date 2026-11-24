// |jit-test| --ion-offthread-compile=off
// Shell: -e 'var MORPHOS_EXPECT_JIT_TIER = 2' -f round-double-boundary.js
// Browser: supply inIon, inJit and getJitCompilerOptions from
// Components.utils.getJSTestingFunctions() before loading as a chrome script.
(function () {
    function check(condition, message) { if (!condition) throw new Error(message); }
    var tier = typeof MORPHOS_EXPECT_JIT_TIER === "undefined" ? null : MORPHOS_EXPECT_JIT_TIER;
    var edge = 0.49999999999999994, floatEdge = 0.4999999701976776;
    var edgeIon = false, edgeJit = false, floatIon = false, floatJit = false;
    function roundedDouble(input) {
        // Keep return observations int32 so inlineMathRound selects MRound.
        var result = Math.round(input);
        var ion = typeof inIon === "function" && inIon() === true;
        var jit = typeof inJit === "function" && inJit() === true;
        if (input === edge) { edgeIon = edgeIon || ion; edgeJit = edgeJit || jit; }
        return result;
    }
    function roundedFloat(input) {
        input = Math.fround(input);
        var result = Math.round(input);
        var ion = typeof inIon === "function" && inIon() === true;
        var jit = typeof inJit === "function" && inJit() === true;
        if (input === floatEdge) { floatIon = floatIon || ion; floatJit = floatJit || jit; }
        return result;
    }
    var doubles = new Float64Array([-3.5, -1.5, 0.25, edge, 0.5, 1.5, 2.5, 792.8]);
    var floatValues = new Float32Array([-3.5, -1.5, 0.25, floatEdge, 0.5, 1.5, 2.5, 792.8]);
    var expected = [-3, -1, 0, 0, 1, 2, 3, 793];
    for (var index = 0; index < 40000; ++index) {
        var slot = index % doubles.length;
        var actual = roundedDouble(doubles[slot]);
        check(actual === expected[slot], "double round at " + index + " value=" + doubles[slot] +
              " actual=" + actual + " expected=" + expected[slot] + " edgeIon=" + edgeIon);
        check(roundedFloat(floatValues[slot]) === expected[slot], "float32 round control " + index);
    }
    // General-number results use a separate function so negative zero and
    // exceptional values do not change the int32-return inlining above.
    function roundedGeneral(input) { return Math.round(input); }
    var general = [-0, -0.1, -0.5, -0.5000000000000001, -1.4999999999999998,
                   -1.5000000000000002, edge, 0.5, 0.5000000000000001,
                   1.4999999999999998, 1.5, 1.5000000000000002,
                   2147483647.5, -2147483648.5, Infinity, -Infinity, NaN];
    var answers = [-0, -0, -0, -1, -1, -2, 0, 1, 1, 1, 2, 2,
                   2147483648, -2147483648, Infinity, -Infinity, NaN];
    for (var round = 0; round < 2000; ++round) {
        var item = round % general.length;
        var result = roundedGeneral(general[item]), answer = answers[item];
        check(answer !== answer ? result !== result : result === answer,
              "general round control " + item);
        if (answer === 0) check(1 / result === 1 / answer, "zero sign control " + item);
    }
    if (tier !== null) {
        check(tier === 0 || tier === 1 || tier === 2, "expected tier");
        var options = getJitCompilerOptions();
        check(options["baseline.enable"] === (tier >= 1 ? 1 : 0), "Baseline option");
        check(options["ion.enable"] === (tier === 2 ? 1 : 0), "Ion option");
        check(edgeJit === (tier >= 1) && floatJit === (tier >= 1), "boundary calls reached JIT");
        check(edgeIon === (tier === 2) && floatIon === (tier === 2), "boundary calls reached Ion after round");
    }
    var message = "MORPHOS_ROUND_BOUNDARY_PASS tier=" + tier + " edgeIon=" + edgeIon +
        " floatIon=" + floatIon + " edgeJit=" + edgeJit + " floatJit=" + floatJit;
    if (typeof print === "function") print(message);
    else if (typeof dump === "function") dump(message + "\n");
})();
