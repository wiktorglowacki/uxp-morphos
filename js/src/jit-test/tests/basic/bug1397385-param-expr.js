
function f(a = eval(`
    function g() {
        'use strict';
        return this;
    }

    with ({}) {
        g() /* implicit return value */
    }
    `)) {
    return a
};

assertEq(f(), undefined);


// BlueFox: the non-strict form and a with() inside eval in a parameter.
function f2(a = eval(`
    function g2() { return this; }
    with ({}) { g2() }
    `)) {
    return a
};
assertEq(f2(), this);

var obj = { m() { return this; } };
function f3(a = eval("with (obj) { m() }")) { return a; }
assertEq(f3(), obj);
