// Exercise own/inherited getters, rectification, calls that GC, and guard failures.
var key = Symbol('getter');
var calls = 0;
function getter(a, b, c) {
    assertEq(arguments.length, 0);
    assertEq(a, undefined);
    assertEq(b, undefined);
    assertEq(c, undefined);
    assertJitStackInvariants();
    if (++calls % 100 === 0)
        gc();
    return this.value;
}
var own = {value: 17};
var proto = {};
Object.defineProperty(own, 'prop', {get: getter, configurable: true});
Object.defineProperty(proto, 'prop', {get: getter, configurable: true});
Object.defineProperty(proto, key, {get: getter, configurable: true});
var child = Object.create(proto);
child.value = 23;
function read(o) { return o.prop; }
function readElement(o, k) { return o[k]; }
for (var i = 0; i < 500; i++) {
    assertEq(read(own), 17);
    assertEq(read(child), 23);
    assertEq(readElement(child, key), 23);
    assertEq(readElement(child, 'prop'), 23);
}
Object.defineProperty(proto, 'prop', {get: function() { return 'changed'; }});
Object.defineProperty(own, 'prop', {value: 41});
for (var i = 0; i < 100; i++) {
    assertEq(read(own), 41);
    assertEq(read(child), 'changed');
    assertEq(readElement(child, 'prop'), 'changed');
    assertEq(readElement(child, key), 23);
}
var throwing = {get prop() { throw 37; }};
for (var i = 0; i < 100; i++) {
    try {
        read(throwing);
        assertEq(true, false);
    } catch (e) {
        assertEq(e, 37);
    }
}
