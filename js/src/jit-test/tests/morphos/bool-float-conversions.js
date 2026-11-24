// |jit-test| --ion-offthread-compile=off
// Shell: -e 'var MORPHOS_EXPECT_JIT_TIER = 2' -f bool-float-conversions.js
// Browser: supply inIon, inJit and getJitCompilerOptions from
// Components.utils.getJSTestingFunctions() before loading as a chrome script.
(function () {
    function check(condition, message) {
        if (!condition) throw new Error(message);
    }
    var tier = typeof MORPHOS_EXPECT_JIT_TIER === "undefined" ? null : MORPHOS_EXPECT_JIT_TIER;
    var trueIon = false, falseIon = false, trueJit = false, falseJit = false;
    var storage = new Float32Array(1);
    function roundValue(value) {
        // Typed scalar stores insert MToFloat32 even for a primitive Value
        // union; mixed-type Math.fround instead uses a VM call in this engine.
        storage[0] = value;
        var result = storage[0];
        // Observe each boolean path after conversion: entry-only proof could
        // conceal a bailout that finishes correctly in a lower tier.
        var ion = typeof inIon === "function" && inIon() === true;
        var jit = typeof inJit === "function" && inJit() === true;
        if (value === true) { trueIon = trueIon || ion; trueJit = trueJit || jit; }
        if (value === false) { falseIon = falseIon || ion; falseJit = falseJit || jit; }
        return result;
    }
    var inputs = [false, true, 0, 1, 3.5, -17.25, null, undefined, -0];
    var expected = [0, 1, 0, 1, 3.5, -17.25, 0, NaN, -0];
    for (var index = 0; index < 40000; ++index) {
        var slot = index % inputs.length;
        var result = roundValue(inputs[slot]);
        var correct = expected[slot] !== expected[slot] ? result !== result : result === expected[slot];
        if (expected[slot] === 0) correct = correct && 1 / result === 1 / expected[slot];
        check(correct, "mixed boolean float conversion at " + index + " slot " + slot);
    }
    if (tier !== null) {
        check(tier === 0 || tier === 1 || tier === 2, "expected tier");
        var options = getJitCompilerOptions();
        check(options["baseline.enable"] === (tier >= 1 ? 1 : 0), "Baseline option");
        check(options["ion.enable"] === (tier === 2 ? 1 : 0), "Ion option");
        check(trueJit === (tier >= 1) && falseJit === (tier >= 1), "both booleans reached expected JIT tier");
        check(trueIon === (tier === 2) && falseIon === (tier === 2), "both booleans reached Ion after conversion");
    }
    var message = "MORPHOS_BOOL_FLOAT_PASS tier=" + tier + " trueIon=" + trueIon +
        " falseIon=" + falseIon + " trueJit=" + trueJit + " falseJit=" + falseJit;
    if (typeof print === "function") print(message);
    else if (typeof dump === "function") dump(message + "\n");
})();
