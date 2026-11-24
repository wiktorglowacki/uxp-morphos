// Bug 1340145: HTML-like comments are not recognised in module code.

function assertModuleSyntaxError(source) {
    let caught = false;
    try {
        parseModule(source);
    } catch (e) {
        caught = e instanceof SyntaxError;
    }
    assertEq(caught, true, "expected SyntaxError for: " + source);
}

assertModuleSyntaxError("<!-- comment");
assertModuleSyntaxError("var a;\n--> comment");

// In a module this is an ordinary expression: a < !(--b). lt is compiled
// lazily, so this also checks that delazification tokenizes it the same way.
let m = parseModule(`
    function lt(a, b) { return a <!--b; }
    export let r1 = lt(1, 3);
    export let r2 = lt(0, 1);
`);
m.declarationInstantiation();
m.evaluation();
// lt(1, 3): 1 < !(2) -> 1 < false -> false; lt(0, 1): 0 < !(0) -> 0 < true -> true.
assertEq(getModuleEnvironmentValue(m, "r1"), false);
assertEq(getModuleEnvironmentValue(m, "r2"), true);

// Scripts keep the legacy behaviour.
assertEq(eval("1 <!-- comment\n"), 1);
assertEq(eval("2\n--> comment\n"), 2);
assertEq(Function("a", "b", "return a <!--b;\n")(1, 2), 1);
