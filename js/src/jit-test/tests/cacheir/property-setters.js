function writeValue(object, value) { return object.value = value; }
function setter(value, unused) {
    assertEq(unused, undefined);
    this.seen = value;
    return 93;
}
var prototype = {};
Object.defineProperty(prototype, 'value', {set: setter, configurable: true});
var inherited = Object.create(prototype);
var own = {};
Object.defineProperty(own, 'value', {set: setter, configurable: true});
for (var i = 0; i < 2000; i++) {
    var receiver = i % 2 ? own : inherited;
    assertEq(writeValue(receiver, i), i);
    assertEq(receiver.seen, i);
}
var payload = {value: 37};
assertEq(writeValue(own, payload), payload);
gc();
assertEq(own.seen.value, 37);
Object.defineProperty(prototype, 'value', {set: function(value) { this.seen = value + 1; }});
assertEq(writeValue(inherited, 41), 41);
assertEq(inherited.seen, 42);
var error = {};
Object.defineProperty(own, 'value', {set: function() { throw error; }});
try {
    writeValue(own, 1);
    throw new Error('setter did not throw');
} catch (caught) {
    assertEq(caught, error);
}

// Exercise a native setter and preserve the original assignment result.
function setPrototype(object, prototype) { return object.__proto__ = prototype; }
var nativeReceiver = {};
for (var i = 0; i < 2000; i++) {
    var proto = i % 2 ? prototype : own;
    assertEq(setPrototype(nativeReceiver, proto), proto);
    assertEq(Object.getPrototypeOf(nativeReceiver), proto);
}
var symbol = Symbol('setter');
var symbolReceiver = {};
Object.defineProperty(symbolReceiver, symbol, {set: setter});
for (var i = 0; i < 1000; i++) {
    assertEq(symbolReceiver[symbol] = payload, payload);
    assertEq(symbolReceiver.seen, payload);
}

// Clone a GC-capable Updated stub while the scripted setter remains on stack.
var debuggee = newGlobal();
var debuggerObject = new Debugger();
debuggerObject.onEnterFrame = function() {};
debuggee.enableInstrumentation = function() { debuggerObject.addDebuggee(debuggee); };
debuggee.eval(`
    var armed = false;
    var receiver = {set value(value) {
        if (armed) {
            armed = false;
            enableInstrumentation();
        }
        this.seen = value;
    }};
    function write(object, value) { return object.value = value; }
    for (var i = 0; i < 1000; i++) assertEq(write(receiver, i), i);
    armed = true;
    assertEq(write(receiver, 43), 43);
    assertEq(receiver.seen, 43);
    assertEq(write(receiver, 47), 47);
    assertEq(receiver.seen, 47);
`);
debuggerObject.removeAllDebuggees();
