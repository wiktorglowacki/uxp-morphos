// Strings, lazy arguments, and materialized arguments share the GetElem IR path.
function charAt(str, index) { return str[index]; }
for (var i = 0; i < 100; i++) {
    assertEq(charAt("abc", 1), "b");
    assertEq(charAt("abc", -1), undefined);
    assertEq(charAt("abc", 3), undefined);
    assertEq(charAt("a\u2603c", 1), "\u2603");
}
function lazy(index, value) { return arguments[index]; }
function mapped(index, value) {
    var args = arguments;
    value += 1;
    return args[index];
}
function unmapped(index, value) {
    "use strict";
    var args = arguments;
    value += 1;
    return args[index];
}
for (var i = 0; i < 100; i++) {
    assertEq(lazy(1, 12), 12);
    assertEq(lazy(2, 12), undefined);
    assertEq(mapped(1, 12), 13);
    assertEq(unmapped(1, 12), 12);
}
function changedArgs(index, change) {
    var args = arguments;
    if (change === 1) delete args[0];
    if (change === 2) Object.defineProperty(args, "0", { get: function() { return 91; } });
    if (change === 3) args.length = 0;
    return args[index];
}
for (var i = 0; i < 100; i++) assertEq(changedArgs(0, 0), 0);
assertEq(changedArgs(0, 1), undefined);
assertEq(changedArgs(0, 2), 91);
assertEq(changedArgs(0, 3), 0);
