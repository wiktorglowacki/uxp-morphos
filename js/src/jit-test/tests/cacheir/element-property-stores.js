function writeElement(object, key, value) { return object[key] = value; }
var symbol = Symbol('write');
var object = {x: 0, y: 0};
object[symbol] = 0;
var keys = ['x', 'y', symbol];
for (var i = 0; i < 3000; i++) {
    var key = keys[i % keys.length];
    var value = [i, 'text', null, {value: i}, BigInt(i)][i % 5];
    assertEq(writeElement(object, key, value), value);
    assertEq(object[key], value);
}
var conversions = 0;
var computed = {[Symbol.toPrimitive]: function() { conversions++; return symbol; }};
var payload = {value: 79};
assertEq(writeElement(object, computed, payload), payload);
assertEq(object[symbol], payload);
assertEq(conversions, 1);
var prototype = {};
function setter(value, unused) { assertEq(unused, undefined); this.seen = value; }
Object.defineProperty(prototype, 'value', {set: setter});
Object.defineProperty(prototype, symbol, {set: setter});
var receiver = Object.create(prototype);
for (var i = 0; i < 1000; i++) {
    var key = i % 2 ? symbol : 'value';
    assertEq(writeElement(receiver, key, i), i);
    assertEq(receiver.seen, i);
}
for (var i = 0; i < 1000; i++) {
    var target = Object.create(null);
    assertEq(writeElement(target, keys[i % 3], payload), payload);
    assertEq(target[keys[i % 3]], payload);
}
var array = [];
for (var i = 0; i < 1000; i++) {
    var key = i % 2 ? 'length' : 'named';
    assertEq(writeElement(array, key, i % 16), i % 16);
    assertEq(array[key], i % 16);
}
Object.defineProperty(array, 'length', {writable: false});
var poisoned = {valueOf: function() { throw new Error('readonly length coerced'); }};
assertEq(writeElement(array, 'length', poisoned), poisoned);
gc();
assertEq(object[symbol], payload);

var debuggee = newGlobal();
var debuggerObject = new Debugger();
debuggerObject.onEnterFrame = function() {};
debuggee.enableInstrumentation = function() { debuggerObject.addDebuggee(debuggee); };
debuggee.eval(`
    var armed = false;
    var receiver = {set value(value) {
        if (armed) { armed = false; enableInstrumentation(); }
        this.seen = value;
    }};
    function write(object, key, value) { return object[key] = value; }
    for (var i = 0; i < 1000; i++) assertEq(write(receiver, 'value', i), i);
    armed = true;
    assertEq(write(receiver, 'value', 43), 43);
    assertEq(receiver.seen, 43);
    assertEq(write(receiver, 'value', 47), 47);
    assertEq(receiver.seen, 47);
`);
debuggerObject.removeAllDebuggees();
