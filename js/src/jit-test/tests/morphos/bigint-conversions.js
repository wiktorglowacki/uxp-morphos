// Shared BigInt native-helper regressions; does not change JIT configuration.
(function () {
  var count = 0, failures = 0;
  function emit(row) {
    var text = JSON.stringify(row);
    if (typeof print === "function") print(text);
    else if (typeof dump === "function") dump(text + "\n");
    else console.log(text);
  }
  function show(value) {
    return value === Infinity ? "Infinity" : value === -Infinity ? "-Infinity" : value;
  }
  function check(name, actual, expected) {
    var pass = actual === expected;
    emit({name: name, expected: show(expected), actual: show(actual), pass: pass});
    count++;
    if (!pass) failures++;
  }
  function number(name, input, expected) {
    check(name + "-positive", Number(input), expected);
    check(name + "-negative", Number(-input), -expected);
  }
  if (typeof getJitCompilerOptions === "function")
    emit({kind: "jit-mode", options: getJitCompilerOptions()});

  // Never stringify a possibly noncanonical OLD truncation result.
  var z = BigInt.asUintN(65, 1267650600228229401496703205376n);
  check("uint65-zero-equality", z === 0n, true);
  check("uint65-zero-truthiness", Boolean(z), false);
  z = BigInt.asIntN(65, 1267650600228229401496703205376n);
  check("int65-zero-equality", z === 0n, true);
  check("int65-zero-truthiness", Boolean(z), false);
  check("uint65-small-result", BigInt.asUintN(65, 1267650600228229401496703205383n) === 7n, true);
  check("uint96-retained-digit", BigInt.asUintN(96, 1267651809154049016125877911559n) === 1208925819614629174706183n, true);
  check("uint96-sign-bit", BigInt.asUintN(96, 1307264681485361570293475180551n) === 39614081257132168796771975175n, true);
  check("uint128-retained-digit", BigInt.asUintN(128, 1393796580100460804880810020571018923343879n) === 5192296858534827628530496329220103n, true);
  check("uint64-fast-path", BigInt.asUintN(64, 1267650600228229401496703205383n) === 7n, true);
  check("uint65-no-truncation", BigInt.asUintN(65, 7n) === 7n, true);
  check("uint96-negative-control", BigInt.asUintN(96, -1n) === 79228162514264337593543950335n, true);
  check("int65-small-result", BigInt.asIntN(65, 1267650600228229401496703205383n) === 7n, true);
  check("int96-retained-digit", BigInt.asIntN(96, 1267651809154049016125877911559n) === 1208925819614629174706183n, true);
  check("int96-sign-bit", BigInt.asIntN(96, 1307264681485361570293475180551n) === -39614081257132168796771975161n, true);
  check("int128-retained-digit", BigInt.asIntN(128, 1393796580100460804880810020571018923343879n) === 5192296858534827628530496329220103n, true);
  check("int64-fast-path", BigInt.asIntN(64, 1267650600228229401496703205383n) === 7n, true);
  check("int65-no-truncation", BigInt.asIntN(65, 7n) === 7n, true);
  check("int96-negative-control", BigInt.asIntN(96, -1n) === -1n, true);

  // Below halfway, halfway with even/odd retained significand, and above.
  number("number54-below-half", 18014398509481985n, 18014398509481984);
  number("number54-half-even", 18014398509481986n, 18014398509481984);
  number("number54-above-half", 18014398509481987n, 18014398509481988);
  number("number54-half-odd", 18014398509481990n, 18014398509481992);

  // The low sticky bit is in a digit omitted from shiftedMantissa.
  number("number117-half-even", 166153499473114502559719956244594688n, 1.661534994731145e+35);
  number("number117-omitted-sticky", 166153499473114502559719956244594689n, 1.6615349947311452e+35);
  number("number128-half-even", 340282366920938501242306470388929921024n, 3.402823669209385e+38);
  number("number128-omitted-sticky", 340282366920938501242306470388929921025n, 3.4028236692093854e+38);

  number("number-exponent-carry", 36028797018963967n, 36028797018963968);

  // Finite/infinite boundary, including an exact halfway carry.
  number("number-below-overflow", 179769313486231580793728971405303415079934132710037826936173778980444968292764750946649017977587207096330286416692887910946555547851940402630657488671505820681908902000708383676273854845817711531764475730270069855571366959622842914819860834936475292719074168444365510704342711559699508093042880177904174497791n, Number.MAX_VALUE);
  number("number-half-overflow", 179769313486231580793728971405303415079934132710037826936173778980444968292764750946649017977587207096330286416692887910946555547851940402630657488671505820681908902000708383676273854845817711531764475730270069855571366959622842914819860834936475292719074168444365510704342711559699508093042880177904174497792n, Infinity);
  number("number-above-overflow", 179769313486231580793728971405303415079934132710037826936173778980444968292764750946649017977587207096330286416692887910946555547851940402630657488671505820681908902000708383676273854845817711531764475730270069855571366959622842914819860834936475292719074168444365510704342711559699508093042880177904174497793n, Infinity);

  emit({summary: true, cases: count, failures: failures,
        scope: "Shared native helpers; mode header does not prove per-call JIT compilation."});
  if (failures) throw new Error("BigInt conversion failures: " + failures);
})();
