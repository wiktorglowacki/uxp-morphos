function append(object, key, value) { return object[key] = value; }
function strictAppend(object, key, value) { 'use strict'; return object[key] = value; }
var strictTarget = [0];
for (var i = 0; i < 1000; i++) assertEq(strictAppend(strictTarget, 0, i), i);

var frozenPrototype = Object.freeze([7, 11, 13, 17]);
for (var key of [1, 3]) {
    var target = [1, , 3];
    Object.setPrototypeOf(target, frozenPrototype);
    for (var i = 0; i < 1000; i++) {
        assertEq(append(target, key, i), i);
        assertEq(Object.prototype.hasOwnProperty.call(target, key), false);
        assertEq(target[key], frozenPrototype[key]);
        assertEq(target.length, 3);
    }
    for (var i = 0; i < 100; i++) {
        var threw = false;
        try { strictAppend(target, key, 71); } catch (e) { threw = e instanceof TypeError; }
        assertEq(threw, true);
    }
    assertEq(Object.prototype.hasOwnProperty.call(target, key), false);
}
for (var key of [1, 3]) {
    var prototype = [7, 11, 13, 17];
    var target = [1, , 3];
    Object.setPrototypeOf(target, prototype);
    for (var i = 0; i < 1000; i++) {
        delete target[key];
        target.length = 3;
        assertEq(append(target, key, i), i);
        assertEq(target[key], i);
    }
    delete target[key];
    target.length = 3;
    Object.freeze(prototype);
    gc();
    assertEq(append(target, key, 73), 73);
    assertEq(Object.prototype.hasOwnProperty.call(target, key), false);
    assertEq(target[key], prototype[key]);
    assertEq(target.length, 3);
    var threw = false;
    try { strictAppend(target, key, 79); } catch (e) { threw = e instanceof TypeError; }
    assertEq(threw, true);
}
