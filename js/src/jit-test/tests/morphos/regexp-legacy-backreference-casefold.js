// Host oracle or native shell; no tier/configuration mutation.
(function () {
  var failures = 0, count = 0;
  function emit(row) {
    var text = JSON.stringify(row);
    if (typeof print === "function") print(text);
    else if (typeof dump === "function") dump(text + "\n");
    else console.log(text);
  }
  if (typeof getJitCompilerOptions === "function")
    emit({kind: "jit-mode", options: getJitCompilerOptions()});
  function check(name, source, input, flags, expected) {
    var actual = new RegExp(source, flags).test(input);
    emit({name: name, flags: flags, expected: expected,
          actual: actual, pass: actual === expected});
    count++;
    if (actual !== expected) failures++;
  }
  ["i", "iu"].forEach(function (flags) {
    check("sigma", "^(\\u03a3)\\1$", "\u03a3\u03c2", flags, true);
    check("kelvin", "^(\\u212a)\\1$", "\u212ak", flags, flags === "iu");
    check("long-s-ascii-boundary", "^(\\u017f)\\1$", "\u017fs", flags, flags === "iu");
    // Wildcard capture isolates the helper from literal-atom case expansion.
    check("greek-multi-unit-uppercase", "^(.)\\1$", "\u1f80\u1f88", flags, flags === "iu");
    check("ascii-positive-control", "^(.)\\1$", "aA", flags, true);
  });
  emit({summary: true, cases: count, failures: failures,
        scope: "Correctness only; JS tier does not prove native RegExp compilation."});
  if (failures) throw new Error("casefold failures: " + failures);
})();
