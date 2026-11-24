function assign(object, value) { return object.x = value; }
function initialize(value) { return {x: value}; }
var object = {x: 0};
var received = 0;
var setter = {set x(value) {
    received = value;
    arguments[0] = 99;
    if (value === 501 && typeof bailout === 'function') bailout();
    if (value % 71 === 0 && typeof gc === 'function') gc();
}};
for (var i = 0; i < 1500; i++) {
    assertEq(assign(object, i), i);
    assertEq(object.x, i);
    assertEq(initialize(i).x, i);
    assertEq(assign(setter, i), i);
    assertEq(received, i);
}
function strictAssign(object, value) { 'use strict'; return object.x = value; }
var fixed = Object.freeze({x: 7});
for (var i = 0; i < 50; i++) {
    assertEq(assign(fixed, 17), 17);
    assertEq(fixed.x, 7);
    var threw = false;
    try { strictAssign(fixed, 19); } catch (error) { threw = error instanceof TypeError; }
    assertEq(threw, true);
}
function aliased(value) {
    eval('');
    var local = value;
    function update(v) { return local = v; }
    assertEq(update(value + 1), value + 1);
    return local;
}
for (var i = 0; i < 1000; i++) assertEq(aliased(i), i + 1);
