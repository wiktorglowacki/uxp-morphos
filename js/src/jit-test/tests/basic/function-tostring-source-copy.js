// Returned source must survive GC and retain exact characters. The lambda's
// toSource path must still add parentheses, while toString must not.
for (var text of ["ascii", "café", "Ω𝄞"]) {
    var source = "function value() { return '" + text + "'; }";
    var value = eval("(" + source + ")");
    var saved = value.toString();
    assertEq(saved, source);
    assertEq(value.toSource(), "(" + source + ")");
    gc();
    assertEq(saved, source);
    assertEq(eval("(" + saved + ")")(), text);
}

function declaration() { return 42; }
assertEq(declaration.toSource(), declaration.toString());
assertEq(decompileFunction(declaration), declaration.toString());

var arrow = x => x + 1;
assertEq(arrow.toSource(), arrow.toString());
assertEq(arrow.toString(), "x => x + 1");
assertEq(Math.max.toString().indexOf("[native code]") >= 0, true);

var foreign = newGlobal().eval("(function foreign() { return 'é'; })");
var foreignSource = foreign.toString();
gc();
assertEq(foreignSource, "function foreign() { return 'é'; }");
assertEq(foreign(), "é");
