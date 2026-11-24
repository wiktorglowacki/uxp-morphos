// |jit-test| --ion-offthread-compile=off
// Browser harness supplies inIon/inJit/getJitCompilerOptions and MORPHOS_EXPECT_JIT_TIER.
(function () {
    function check(ok, message) { if (!ok) throw new Error(message); }
    function emit(row) {
        var message = "MORPHOS_ARITHMETIC " + JSON.stringify(row);
        if (typeof print === "function") print(message);
        else if (typeof dump === "function") dump(message + "\n");
    }
    function same(a, b) { return b !== b ? a !== a : a === b && (b !== 0 || 1 / a === 1 / b); }
    function show(n) { return n === 0 ? (1 / n < 0 ? "-0" : "+0") : String(n); }
    var tier = typeof MORPHOS_EXPECT_JIT_TIER === "undefined" ? null : MORPHOS_EXPECT_JIT_TIER;
    var tiny = Number.MIN_VALUE, floatTiny = Math.pow(2, -149);
    // Explicit answers keep the oracle independent of the operation being compiled.
    var rounding = [
        [0, 0, 0], [-0, -0, -0], [tiny, 0, 1], [-tiny, -1, -0],
        [floatTiny, 0, 1], [-floatTiny, -1, -0],
        [0.25, 0, 1], [-0.25, -1, -0], [0.9999999999999999, 0, 1],
        [1.0000000000000002, 1, 2], [-0.9999999999999999, -1, -0],
        [-1.0000000000000002, -2, -1], [1, 1, 1], [-1, -1, -1],
        [2147483647, 2147483647, 2147483647], [2147483647.5, 2147483647, 2147483648],
        [2147483648, 2147483648, 2147483648], [-2147483648, -2147483648, -2147483648],
        [-2147483648.5, -2147483649, -2147483648],
        [Infinity, Infinity, Infinity], [-Infinity, -Infinity, -Infinity], [NaN, NaN, NaN]
    ];
    var floats = [
        [0, 0, 0], [-0, -0, -0], [floatTiny, 0, 1], [-floatTiny, -1, -0],
        [0.25, 0, 1], [-0.25, -1, -0], [0.9999999403953552, 0, 1],
        [1.0000001192092896, 1, 2], [-0.9999999403953552, -1, -0],
        [-1.0000001192092896, -2, -1], [1, 1, 1], [-1, -1, -1],
        [2147483520, 2147483520, 2147483520], [2147483648, 2147483648, 2147483648],
        [-2147483648, -2147483648, -2147483648], [-2147483904, -2147483904, -2147483904],
        [Infinity, Infinity, Infinity], [-Infinity, -Infinity, -Infinity], [NaN, NaN, NaN]
    ];
    var divide = [[84, 7, 12], [-84, 7, -12], [84, -7, -12], [-84, -7, 12],
        [7, 2, 3.5], [-7, 2, -3.5], [0, -7, -0], [0, 7, 0],
        [1, 0, Infinity], [-1, 0, -Infinity], [0, 0, NaN],
        [-2147483648, -1, 2147483648], [-2147483648, 1, -2147483648],
        [2147483647, 1, 2147483647], [2147483647, 2, 1073741823.5]];
    var remainder = [[85, 7, 1], [-85, 7, -1], [85, -7, 1], [-85, -7, -1],
        [0, -7, 0], [-84, 7, -0], [-84, -7, -0], [84, -7, 0],
        [1, 0, NaN], [-1, 0, NaN], [0, 0, NaN], [-2147483648, -1, -0],
        [-2147483648, 3, -2], [2147483647, 3, 1]];
    var suites = [];
    function roundSuite(name, expression, table, column) {
        var cases = [];
        for (var i = 0; i < table.length; ++i) cases.push([table[i][0], 0, table[i][column]]);
        suites.push([name, expression, cases, 11.25, 0, column === 1 ? 11 : 12]);
    }
    roundSuite("floor", "Math.floor(x)", rounding, 1);
    roundSuite("ceil", "Math.ceil(x)", rounding, 2);
    roundSuite("floorFloat32", "Math.floor(Math.fround(x))", floats, 1);
    roundSuite("ceilFloat32", "Math.ceil(Math.fround(x))", floats, 2);
    suites.push(["divide", "x / y", divide, 84, 7, 12]);
    suites.push(["remainder", "x % y", remainder, 85, 7, 1]);
    function truncated(name, expression, cases, a, b, answer) {
        var values = [];
        for (var i = 0; i < cases.length; ++i) values.push([cases[i][0], cases[i][1], cases[i][2] | 0]);
        suites.push([name, expression, values, a, b, answer]);
    }
    truncated("divideInt32", "(x / y) | 0", divide, 84, 7, 12);
    truncated("remainderInt32", "(x % y) | 0", remainder, 85, 7, 1);
    // Unary minus: only 0 and INT32_MIN leave int32 (they give -0 and
    // 2147483648), and INT32_MAX must stay int32.  INT32_MIN has no int32
    // literal -- a numeric literal is a double -- so "| 0" builds the int32
    // payload the -x Baseline stub's guard has to reject.
    suites.push(["negate", "-x",
        [[0, 0, -0], [-0, 0, 0], [2147483647, 0, -2147483647],
         [2147483648 | 0, 0, 2147483648]], 12, 0, -12]);
    suites.push(["dividePowerOfTwo", "(x / 8) | 0",
        [[-17, 0, -2], [-7, 0, 0], [-8, 0, -1], [-2147483648, 0, -268435456],
         [2147483647, 0, 268435455]], 96, 0, 12]);
    var failures = 0, count = 0;
    for (var suiteIndex = 0; suiteIndex < suites.length; ++suiteIndex) {
        var suite = suites[suiteIndex];
        for (var index = 0; index < suite[2].length; ++index) {
            // Fresh script per edge keeps exceptional return feedback from
            // replacing later int32 operations with generic native calls.
            var operation = new Function("x", "y", "s",
                "s.beforeJit = typeof inJit === 'function' && inJit() === true;" +
                "s.beforeIon = typeof inIon === 'function' && inIon() === true;" +
                "var result = " + suite[1] + ";" +
                "s.afterJit = typeof inJit === 'function' && inJit() === true;" +
                "s.afterIon = typeof inIon === 'function' && inIon() === true; return result;");
            var state = { beforeJit: false, beforeIon: false, afterJit: false, afterIon: false };
            for (var warm = 0; warm < 4000; ++warm)
                check(same(operation(suite[3], suite[4], state), suite[5]), "warmup " + suite[0]);
            var warmed = state.afterIon, warmedJit = state.afterJit;
            var entry = suite[2][index], value = operation(entry[0], entry[1], state);
            var ok = same(value, entry[2]);
            var row = { operation: suite[0], caseIndex: index, input: show(entry[0]), divisor: show(entry[1]),
                expected: show(entry[2]), actual: show(value), pass: ok,
                warmIon: warmed, warmJit: warmedJit,
                beforeIon: state.beforeIon, afterIon: state.afterIon,
                beforeJit: state.beforeJit, afterJit: state.afterJit };
            row.recovery = same(operation(suite[3], suite[4], state), suite[5]);
            if (tier !== null) row.tierPass = warmed === (tier === 2) && warmedJit === (tier >= 1) &&
                row.beforeIon === (tier === 2) && row.beforeJit === (tier >= 1);
            else row.tierPass = true;
            if (!ok || !row.recovery || !row.tierPass) ++failures;
            ++count; emit(row);
        }
    }
    if (tier !== null) {
        var options = getJitCompilerOptions();
        check(options["baseline.enable"] === (tier >= 1 ? 1 : 0), "Baseline option");
        check(options["ion.enable"] === (tier === 2 ? 1 : 0), "Ion option");
    }
    emit({ summary: true, cases: count, failures: failures, tier: tier });
    check(failures === 0, "arithmetic failures: " + failures);
})();
