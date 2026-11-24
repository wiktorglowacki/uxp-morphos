// Shell or browser (print/dump); native RegExp selection is independent of JS tier.
// On MorphOS, compare PF_JIT=2 and PF_JIT=0 (which also disables native RegExp).
(function () {
    var failures = 0, count = 0;
    function emit(row) {
        var text = "MORPHOS_REGEXP_BACKREF " + JSON.stringify(row);
        if (typeof print === "function") print(text);
        else if (typeof dump === "function") dump(text + "\n");
        else if (typeof console !== "undefined") console.log(text);
    }
    if (typeof getJitCompilerOptions === "function")
        emit({kind: "jit-mode", options: getJitCompilerOptions()});
    function units(text) {
        var out = [];
        for (var i = 0; i < text.length; ++i) out.push(text.charCodeAt(i));
        return out;
    }
    function check(name, source, flags, input, expected) {
        var actual = null, error = null;
        try {
            var match = new RegExp(source, flags).exec(input);
            if (match) actual = {index: match.index, match: units(match[0]), capture: units(match[1])};
        } catch (exception) { error = String(exception); }
        var pass = error === null && JSON.stringify(actual) === JSON.stringify(expected);
        ++count;
        if (!pass) ++failures;
        emit({name: name, flags: flags, expected: expected, actual: actual, error: error, pass: pass});
    }
    var backward = "(?<=\\1(\\u0100))b";
    var matchB = {index: 2, match: [98], capture: [256]};
    ["i", "iu"].forEach(function (flags) {
        check("CHAR16-backward-casefold-positive", backward, flags, "\u0101\u0100b", matchB);
        check("CHAR16-backward-casefold-negative", backward, flags, "\u0102\u0100b", null);
    });
    // Controls isolate direction and the ignore-case helper, with the same two-byte input.
    check("CHAR16-backward-exact-control", backward, "", "\u0100\u0100b", matchB);
    check("CHAR16-backward-sensitive-control", backward, "", "\u0101\u0100b", null);
    check("CHAR16-forward-casefold-control", "(\\u0100)\\1b", "i", "\u0100\u0101b",
          {index: 0, match: [256, 257, 98], capture: [256]});
    check("CHAR16-forward-negative-control", "(\\u0100)\\1b", "i", "\u0100\u0102b", null);
    emit({summary: true, cases: count, failures: failures,
          scope: "Correctness only; JS tier does not prove native RegExp compilation."});
    if (failures) throw new Error("RegExp backward ignore-case failures: " + failures);
})();
