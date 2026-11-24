// Native getter VM calls must monitor results and preserve frames across GC and exceptions.
function read(o) { return o.prop; }
function readElement(o, key) { return o[key]; }
var symbol = Symbol('native');
var own = {};
Object.defineProperty(own, 'prop', {get: Object.prototype.toString, configurable: true});
var proto = {};
Object.defineProperty(proto, 'prop', {get: Object.prototype.toString, configurable: true});
Object.defineProperty(proto, symbol, {get: Object.prototype.toString, configurable: true});
var child = Object.create(proto);
var buffer = new ArrayBuffer(17);
var set = new Set([1, 2, 3]);
var dom = new FakeDOMObject();
function builtins() {
    assertEq(buffer.byteLength, 17);
    assertEq(set.size, 3);
    assertEq(dom.x, 3.14);
}
for (var i = 0; i < 500; i++) {
    assertEq(read(own), '[object Object]');
    assertEq(read(child), '[object Object]');
    assertEq(readElement(child, symbol), '[object Object]');
    builtins();
}
var collecting = {};
Object.defineProperty(collecting, 'prop', {get: gc});
for (var i = 0; i < 30; i++) {
    read(collecting);
    readElement(collecting, 'prop');
}
Object.defineProperty(own, 'prop', {value: 41});
Object.defineProperty(proto, 'prop', {get: function() { bailout(); return 'changed'; }});
for (var i = 0; i < 100; i++) {
    assertEq(read(own), 41);
    assertEq(read(child), 'changed');
    assertEq(readElement(child, symbol), '[object Object]');
}
var throwing = {};
Object.defineProperty(throwing, 'prop', {
    get: Object.getOwnPropertyDescriptor(ArrayBuffer.prototype, 'byteLength').get
});
for (var i = 0; i < 100; i++) {
    var threw = false;
    try { read(throwing); } catch (e) { threw = e instanceof TypeError; }
    assertEq(threw, true);
}
// Mixing numbers and objects selects the shared Ion GetProp stub when optimized.
Object.defineProperty(Number.prototype, 'nativeShared', {get: Object.prototype.toString});
var mixed = {};
Object.defineProperty(mixed, 'nativeShared', {get: Object.prototype.toString, configurable: true});
function shared(o) { return o.nativeShared; }
for (var i = 0; i < 2000; i++)
    assertEq(shared(i & 1 ? 1 : mixed), i & 1 ? '[object Number]' : '[object Object]');
Object.defineProperty(mixed, 'nativeShared', {get: gc});
for (var i = 0; i < 30; i++)
    shared(mixed);
