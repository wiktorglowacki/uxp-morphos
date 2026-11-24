// |jit-test| --ion-offthread-compile=off
// Run in the shell at each JIT tier, or as a browser script.
// Shell: -e 'var MORPHOS_EXPECT_JIT_TIER = 2' -f abi-regressions.js
(function () {
    function check(condition, message) {
        if (!condition)
            throw new Error(message);
    }
    var expectedTier = typeof MORPHOS_EXPECT_JIT_TIER === "undefined"
        ? null : MORPHOS_EXPECT_JIT_TIER;
    var powerInJit = false, powerInIon = false;
    if (expectedTier !== null) {
        check(expectedTier === 0 || expectedTier === 1 || expectedTier === 2,
              "expected JIT tier must be 0, 1 or 2");
        check(typeof getJitCompilerOptions === "function", "shell JIT options hook required");
        var options = getJitCompilerOptions();
        check(options["baseline.enable"] === (expectedTier >= 1 ? 1 : 0),
              "effective Baseline option");
        check(options["ion.enable"] === (expectedTier === 2 ? 1 : 0),
              "effective Ion option");
    }
    function power(base, exponent) {
        var value = Math.pow(base, exponent);
        if (typeof inJit === "function" && inJit() === true)
            powerInJit = true;
        if (typeof inIon === "function" && inIon() === true)
            powerInIon = true;
        return value;
    }
    function referencePower(base, exponent) {
        var value = 1;
        for (var n = Math.abs(exponent); n; n--)
            value *= base;
        return exponent < 0 ? 1 / value : value;
    }
    function equal(left, right) {
        return left === right;
    }
    for (var i = 0; i < 30000; i++) {
        var base = 1.03125 + (i % 7) / 16;
        var exponent = (i % 23) - 11;
        var expected = referencePower(base, exponent);
        check(Math.abs(power(base, exponent) - expected) <= expected * 1e-12,
              "mixed double/int ABI at " + i);
        var text = "prefix-" + i + "-suffix";
        var copy = text.split("").join("");
        check(equal(text, copy) === true, "true Boolean outparam at " + i);
        // Equal-length non-atoms take the VM string-comparison path in Ion.
        check(equal(text, copy.slice(0, -1) + "X") === false,
              "false Boolean outparam at " + i);
    }
    if (expectedTier !== null) {
        check(powerInJit === (expectedTier >= 1), "power executed at expected JIT tier");
        check(powerInIon === (expectedTier === 2), "power executed at expected Ion tier");
        print("MORPHOS_JIT_TIER_PASS tier=" + expectedTier +
              " powerJit=" + powerInJit + " powerIon=" + powerInIon);
    }
    var target = {value: 0};
    var proxy = new Proxy(target, {
        get: function (object, name) { return object[name]; },
        set: function (object, name, value) { object[name] = value; return true; }
    });
    for (var j = 0; j < 4000; j++) {
        proxy.value = j;
        check(proxy.value === j, "proxy Handle ABI at " + j);
        check(("value" in proxy) === true, "true property Boolean at " + j);
        check(("missing" in proxy) === false, "false property Boolean at " + j);
        if (typeof gc === "function" && j % 500 === 0)
            gc();
    }
    if (typeof document !== "undefined") {
        var parent = document.createElement("div");
        document.body.appendChild(parent);
        for (var k = 0; k < 2000; k++) {
            var child = document.createElement("span");
            child.textContent = "value-" + k;
            parent.appendChild(child);
            check(child.textContent === "value-" + k, "DOM Handle ABI at " + k);
            parent.removeChild(child);
        }
        parent.parentNode.removeChild(parent);
        document.title = "MORPHOS_JIT_REGRESSIONS_PASS";
    }
    if (typeof print === "function")
        print("MORPHOS_JIT_REGRESSIONS_PASS");
})();
