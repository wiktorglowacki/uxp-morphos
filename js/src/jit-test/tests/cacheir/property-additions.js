function addValue(object, value) { return object.value = value; }
function target(count) {
    var object = Object.create(null);
    for (var i = 0; i < count; i++) object['field' + i] = 0;
    return object;
}
for (var count = 0; count < 40; count++) {
    for (var i = 0; i < 200; i++) {
        var receiver = target(count);
        var value = [i, 'text', null, {value: i}, BigInt(i)][i % 5];
        assertEq(addValue(receiver, value), value);
        assertEq(receiver.value, value);
    }
}
var retained = target(21);
var payload = {value: 37};
assertEq(addValue(retained, payload), payload);
gc();
assertEq(retained.value.value, 37);
var inheritedSetterCalls = 0;
var prototype = {set value(value) { inheritedSetterCalls++; this.seen = value; }};
for (var i = 0; i < 1000; i++) {
    var receiver = Object.create(prototype);
    assertEq(addValue(receiver, i), i);
    assertEq(receiver.seen, i);
    assertEq(Object.prototype.hasOwnProperty.call(receiver, 'value'), false);
}
assertEq(inheritedSetterCalls, 1000);
var frozen = Object.preventExtensions({});
assertEq(addValue(frozen, 41), 41);
assertEq(Object.prototype.hasOwnProperty.call(frozen, 'value'), false);
function strictAdd(object, value) { 'use strict'; return object.value = value; }
try {
    strictAdd(frozen, 43);
    throw new Error('nonextensible receiver accepted');
} catch (error) {
    assertEq(error instanceof TypeError, true);
}
var proxyCalls = 0;
var proxy = new Proxy({}, {set: function(object, key, value) {
    assertEq(key, 'value');
    proxyCalls++;
    object[key] = value;
    return true;
}});
for (var i = 0; i < 1000; i++) assertEq(addValue(proxy, i), i);
assertEq(proxyCalls, 1000);

for (var i = 0; i < 1000; i++) {
    var array = [17, 19, 23];
    var value = {value: i};
    assertEq(addValue(array, value), value);
    assertEq(array.value, value);
    assertEq(array.length, 3);
    assertEq(array[0], 17);
    assertEq(array[2], 23);
}
