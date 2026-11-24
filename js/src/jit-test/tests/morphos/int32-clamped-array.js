// |jit-test| --ion-offthread-compile=off
// Shell: -e 'var MORPHOS_EXPECT_JIT_TIER = 2' -f int32-clamped-array.js
// Browser: provide inIon, inJit and getJitCompilerOptions from
// Components.utils.getJSTestingFunctions() before loading as a chrome script.
(function () {
    function check(condition, message) {
        if (!condition) throw new Error(message);
    }
    var tier = typeof MORPHOS_EXPECT_JIT_TIER === "undefined" ? null : MORPHOS_EXPECT_JIT_TIER;
    var clamped = new Uint8ClampedArray(1), wrapped = new Uint8Array(1);
    var largeIon = false, largeJit = false;
    function storeInteger(value) {
        value = value | 0;
        clamped[0] = value;
        var result = clamped[0];
        // Observe execution after the store/read, so a pre-store bailout
        // cannot masquerade as proof that Ion performed the conversion.
        var ion = typeof inIon === "function" && inIon() === true;
        var jit = typeof inJit === "function" && inJit() === true;
        if (value >= 1073741824) {
            largeIon = largeIon || ion;
            largeJit = largeJit || jit;
        }
        return result;
    }
    var values = [-2147483648, -1073741824, -256, -1, 0, 1, 127, 254,
                  255, 256, 65535, 1073741823, 1073741824, 1073741825,
                  2147483646, 2147483647];
    for (var index = 0; index < 40000; ++index) {
        var value = values[index % values.length];
        var expected = value < 0 ? 0 : value > 255 ? 255 : value;
        check(storeInteger(value) === expected, "int32 clamp at " + index + " value " + value);
        // Ordinary Uint8Array stores retain modulo-256 conversion.
        wrapped[0] = value;
        check(wrapped[0] === (value & 255), "ordinary uint8 conversion");
    }
    // Fractional, tie-to-even and exceptional number behavior remains separate.
    var doubles = [-Infinity, -1.5, -0, 0.5, 1.5, 2.5, 254.5, 255.5, Infinity, NaN];
    var rounded = [0, 0, 0, 0, 2, 2, 254, 255, 255, 0];
    for (var slot = 0; slot < doubles.length; ++slot) {
        clamped[0] = doubles[slot];
        check(clamped[0] === rounded[slot], "double clamp control " + slot);
    }
    if (tier !== null) {
        check(tier === 0 || tier === 1 || tier === 2, "expected tier");
        var options = getJitCompilerOptions();
        check(options["baseline.enable"] === (tier >= 1 ? 1 : 0), "Baseline option");
        check(options["ion.enable"] === (tier === 2 ? 1 : 0), "Ion option");
        check(largeJit === (tier >= 1), "large integer store reached expected JIT tier");
        check(largeIon === (tier === 2), "large integer store reached Ion after conversion");
    }
    var message = "MORPHOS_INT32_CLAMP_PASS tier=" + tier + " largeJit=" + largeJit + " largeIon=" + largeIon;
    if (typeof print === "function") print(message);
    else if (typeof dump === "function") dump(message + "\n");
})();
