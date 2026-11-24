function store(object, key, value) { return object[key] = value; }
var dense = [0, 0, 0, 0];
for (var i = 0; i < 3000; i++) {
    var key = i & 3;
    var value = [i, 1.5, 'text', null, {value: i}, BigInt(i)][i % 6];
    assertEq(store(dense, key, value), value);
    assertEq(dense[key], value);
}
function literal() { return [1, 2, 3]; }
var first = literal(), second = literal();
assertEq(store(first, 0, 19), 19);
assertEq(first[0], 19);
assertEq(second[0], 1);
var frozen = Object.freeze([1, 2, 3]);
assertEq(store(frozen, 1, 99), 99);
assertEq(frozen[1], 2);
function strictStore(object, key, value) { 'use strict'; return object[key] = value; }
for (var i = 0; i < 100; i++) {
    var threw = false;
    try { strictStore(frozen, i % 3, 99); } catch (e) { threw = e instanceof TypeError; }
    assertEq(threw, true);
}
var holes = [1, , 3];
assertEq(store(holes, 1, 23), 23);
assertEq(holes[1], 23);
var seen = 0, prototype = Object.create(Array.prototype);
Object.defineProperty(prototype, '1', {set: function(v) { seen = v; }});
var inherited = [1, , 3];
Object.setPrototypeOf(inherited, prototype);
assertEq(store(inherited, 1, 29), 29);
assertEq(seen, 29);
assertEq(Object.prototype.hasOwnProperty.call(inherited, '1'), false);
var conversions = 0;
var keyObject = {[Symbol.toPrimitive]: function() { conversions++; return '0'; }};
assertEq(store(dense, keyObject, 31), 31);
assertEq(conversions, 1);
assertEq(dense[0], 31);
for (var i = 0; i < 1000; i++) {
    assertEq(store(dense, i & 1 ? '0' : 0, i), i);
    assertEq(dense[0], i);
}
gc();
assertEq(dense[0], 999);
