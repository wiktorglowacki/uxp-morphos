function append(object, key, value) { return object[key] = value; }
for (var i = 0; i < 1500; i++) {
    var array = [];
    for (var index = 0; index < 5; index++) {
        var value = i % 2 ? {value: i + index} : i + index;
        assertEq(append(array, index, value), value);
        assertEq(array[index], value);
        assertEq(array.length, index + 1);
    }
}
var hole = [1, , 3];
for (var i = 0; i < 1500; i++) {
    delete hole[1];
    assertEq(append(hole, 1, i), i);
    assertEq(hole[1], i);
    assertEq(hole.length, 3);
}
var prototype = Object.create(Array.prototype), seen = 0;
Object.defineProperty(prototype, '1', {set: function(value) { seen = value; }});
var inherited = [1, , 3];
Object.setPrototypeOf(inherited, prototype);
assertEq(append(inherited, 1, 41), 41);
assertEq(seen, 41);
assertEq(Object.prototype.hasOwnProperty.call(inherited, '1'), false);
var fixed = [];
Object.defineProperty(fixed, 'length', {writable: false});
assertEq(append(fixed, 0, 43), 43);
assertEq(fixed.length, 0);
assertEq(fixed[0], undefined);
var sealed = Object.preventExtensions([1, , 3]);
assertEq(append(sealed, 1, 47), 47);
assertEq(sealed[1], undefined);
assertEq(append(sealed, 3, 53), 53);
assertEq(sealed.length, 3);
function strictAppend(object, key, value) { 'use strict'; return object[key] = value; }
for (var array of [fixed, sealed, Object.freeze([])]) {
    var threw = false;
    try { strictAppend(array, 7, 59); } catch (e) { threw = e instanceof TypeError; }
    assertEq(threw, true);
}
var sparse = [];
assertEq(append(sparse, 1000, 61), 61);
assertEq(sparse.length, 1001);
assertEq(sparse[999], undefined);
var calls = 0, key = {[Symbol.toPrimitive]: function() { calls++; return '1'; }};
assertEq(append(hole, key, 67), 67);
assertEq(calls, 1);
assertEq(hole[1], 67);
gc();
assertEq(hole[1], 67);
