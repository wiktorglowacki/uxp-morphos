// |jit-test| --ion-offthread-compile=off
// Shell: -e 'var MORPHOS_EXPECT_JIT_TIER = 2' -f same-register-comparisons.js
// Browser: load as a chrome script after supplying inIon, inJit and
// getJitCompilerOptions from Components.utils.getJSTestingFunctions().
(function () {
    function check(value, message) {
        if (!value)
            throw new Error(message);
    }
    var tier = typeof MORPHOS_EXPECT_JIT_TIER === "undefined" ? null : MORPHOS_EXPECT_JIT_TIER;
    var signedIon = false, unsignedIon = false, floatIon = false, signedJit = false;
    var computedLeIon = false, computedGeIon = false;
    function signedBranches(value) {
        value = value | 0;
        var result = 0;
        if (value == value) result |= 1;
        if (value != value) result |= 2;
        if (value < value) result |= 4;
        if (value <= value) result |= 8;
        if (value > value) result |= 16;
        if (value >= value) result |= 32;
        if (value === value) result |= 64;
        if (value !== value) result |= 128;
        // Entry alone is insufficient: a bad branch can bail out and finish
        // correctly in a lower tier. Observe the tier after the comparisons.
        if (typeof inIon === "function" && inIon() === true) signedIon = true;
        if (typeof inJit === "function" && inJit() === true) signedJit = true;
        return result;
    }
    function unsignedBranches(value) {
        value = value >>> 0;
        var result = 0;
        if (value < value) result |= 1;
        if (value <= value) result |= 2;
        if (value > value) result |= 4;
        if (value >= value) result |= 8;
        if (typeof inIon === "function" && inIon() === true) unsignedIon = true;
        return result;
    }
    function floatBranches(value) {
        value = +value;
        var result = 0;
        if (value < value) result |= 1;
        if (value <= value) result |= 2;
        if (value > value) result |= 4;
        if (value >= value) result |= 8;
        if (typeof inIon === "function" && inIon() === true) floatIon = true;
        return result;
    }
    // Produce the compared operand in a GPR immediately before one branch.
    // A parameter/spill slot is also a legal RHS for the other functions.
    function computedLe(left, right, output) {
        var value = ((left | 0) + (right | 0)) | 0;
        if (value <= value) output[0] = 17;
        else output[0] = 29;
        if (typeof inIon === "function" && inIon() === true) computedLeIon = true;
        return output[0];
    }
    function computedGe(left, right, output) {
        var value = ((left | 0) + (right | 0)) | 0;
        if (value >= value) output[0] = 17;
        else output[0] = 29;
        if (typeof inIon === "function" && inIon() === true) computedGeIon = true;
        return output[0];
    }
    var integers = [-2147483648, -1, 0, 1, 2147483647];
    var floats = [-Infinity, -1.25, -0, 0, 1.25, Infinity, NaN];
    var output = [0];
    for (var index = 0; index < 40000; ++index) {
        var integer = integers[index % integers.length];
        var number = floats[index % floats.length];
        check(signedBranches(integer) === 105, "signed self comparison at " + index);
        check(unsignedBranches(integer) === 10, "unsigned self comparison at " + index);
        check(floatBranches(number) === (number !== number ? 0 : 10),
              "floating self comparison at " + index);
        check(computedLe(integer, index, output) === 17, "computed <= branch at " + index);
        check(computedGe(integer, index, output) === 17, "computed >= branch at " + index);
    }
    if (tier !== null) {
        check(tier === 0 || tier === 1 || tier === 2, "expected tier");
        var options = getJitCompilerOptions();
        check(options["baseline.enable"] === (tier >= 1 ? 1 : 0), "Baseline option");
        check(options["ion.enable"] === (tier === 2 ? 1 : 0), "Ion option");
        check(signedJit === (tier >= 1), "signed comparison reached expected JIT tier");
        check(signedIon === (tier === 2), "signed comparison reached expected Ion tier");
        check(unsignedIon === (tier === 2), "unsigned comparison reached expected Ion tier");
        check(floatIon === (tier === 2), "floating comparison reached expected Ion tier");
        check(computedLeIon === (tier === 2), "computed <= branch completed in expected Ion tier");
        check(computedGeIon === (tier === 2), "computed >= branch completed in expected Ion tier");
    }
    var result = "MORPHOS_SELF_COMPARE_PASS tier=" + tier +
        " signedIon=" + signedIon + " unsignedIon=" + unsignedIon + " floatIon=" + floatIon +
        " computedLeIon=" + computedLeIon + " computedGeIon=" + computedGeIon;
    if (typeof print === "function") print(result);
    else if (typeof dump === "function") dump(result + "\n");
})();
