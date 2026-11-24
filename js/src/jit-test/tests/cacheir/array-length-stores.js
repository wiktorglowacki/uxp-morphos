function setLength(array, value) { return array.length = value; }
function strictLength(array, value) { 'use strict'; return array.length = value; }
var array = [];
for (var i = 0; i < 2000; i++) {
    assertEq(setLength(array, i % 32), i % 32);
    assertEq(array.length, i % 32);
    assertEq(strictLength(array, i % 16), i % 16);
    assertEq(array.length, i % 16);
}
var coercions = 0;
var value = {valueOf: function() { coercions++; return 7; }};
assertEq(setLength(array, value), value);
assertEq(array.length, 7);
assertEq(coercions, 2);
Object.defineProperty(array, 'length', {writable: false});
var rejected = {valueOf: function() { throw new Error('readonly length coerced'); }};
assertEq(setLength(array, rejected), rejected);
assertEq(array.length, 7);
try {
    strictLength(array, rejected);
    throw new Error('readonly length accepted');
} catch (error) {
    assertEq(error instanceof TypeError, true);
}
for (var invalid of [-1, 1.5, 4294967296, NaN, Infinity]) {
    try {
        setLength([], invalid);
        throw new Error('invalid length accepted');
    } catch (error) {
        assertEq(error instanceof RangeError, true);
    }
}
for (var invalid of [Symbol('length'), BigInt(1)]) {
    try {
        setLength([], invalid);
        throw new Error('nonnumeric length accepted');
    } catch (error) {
        assertEq(error instanceof TypeError, true);
    }
}
var blocked = [17, 19, 23];
Object.defineProperty(blocked, '2', {configurable: false});
assertEq(setLength(blocked, 1), 1);
assertEq(blocked.length, 3);
assertEq(blocked[2], 23);
try {
    strictLength(blocked, 1);
    throw new Error('nonconfigurable element removed');
} catch (error) {
    assertEq(error instanceof TypeError, true);
}
var debuggee = newGlobal();
var debuggerObject = new Debugger();
debuggerObject.onEnterFrame = function() {};
debuggee.enableInstrumentation = function() { debuggerObject.addDebuggee(debuggee); };
debuggee.eval(`
    var array = [], armed = false;
    var value = {valueOf: function() {
        if (armed) { armed = false; enableInstrumentation(); }
        return 3;
    }};
    function write(array, value) { return array.length = value; }
    for (var i = 0; i < 1000; i++) assertEq(write(array, value), value);
    armed = true;
    assertEq(write(array, value), value);
    assertEq(array.length, 3);
`);
debuggerObject.removeAllDebuggees();
