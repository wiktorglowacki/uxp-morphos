// Bug 1359575: only plain sloppy-mode functions in a block may redeclare
// each other; generator and async function declarations may not (local test,
// no upstream test besides test262).
load(libdir + "asserts.js");

// Plain sloppy functions in the same block: allowed (Annex B.3.3).
eval("{ function f() {} function f() {} }");

for (var src of ["{ function* g() {} function* g() {} }",
                 "{ function g() {} function* g() {} }",
                 "{ function* g() {} function g() {} }",
                 "{ async function g() {} async function g() {} }",
                 "{ function g() {} async function g() {} }",
                 "{ async function g() {} function g() {} }",
                 "'use strict'; { function g() {} function g() {} }"])
{
    assertThrowsInstanceOf(() => eval(src), SyntaxError, src);
}

// Bug 1361317: a block function that does not get Annex B semantics does not
// undo an earlier one that does.
function annexB() {
    var outer;
    { function x() { return 1; } outer = x; }
    { { function x() { return 2; } } let x; }
    return x === outer;
}
assertEq(annexB(), true);

(function() {
    assertEq(typeof arguments, "object");
    { function arguments() {} }
    assertEq(typeof arguments, "function");
})();
