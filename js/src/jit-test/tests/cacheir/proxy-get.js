// Proxy VM calls preserve receiver/key semantics across traps, GC and guard failures.
var symbol = Symbol('proxy');
var target = {prop: 17};
target[symbol] = 23;
var calls = 0;
var proxy = new Proxy(target, {
    get: function(t, key, receiver) {
        assertEq(t, target);
        assertEq(receiver, proxy);
        assertJitStackInvariants();
        if (++calls % 100 === 0)
            gc();
        return Reflect.get(t, key, receiver);
    }
});
function read(o) { return o.prop; }
function readElement(o, key) { return o[key]; }
for (var i = 0; i < 300; i++) {
    assertEq(read(proxy), 17);
    assertEq(readElement(proxy, symbol), 23);
    assertEq(readElement(proxy, 'prop'), 17);
}
assertEq(calls, 900);
target.prop = 'changed';
for (var i = 0; i < 100; i++) {
    assertEq(read(proxy), 'changed');
    assertEq(readElement(proxy, symbol), 23);
    assertEq(read({prop: i}), i);
}
var conversions = 0;
var key = {[Symbol.toPrimitive]: function() { conversions++; return symbol; }};
for (var i = 0; i < 30; i++)
    assertEq(readElement(proxy, key), 23);
assertEq(conversions, 30);
var throwing = new Proxy({}, {get: function() { throw 37; }});
for (var i = 0; i < 100; i++) {
    var caught = 0;
    try { read(throwing); } catch (e) { caught = e; }
    assertEq(caught, 37);
}
var revoked = Proxy.revocable({prop: 41}, {});
for (var i = 0; i < 100; i++)
    assertEq(read(revoked.proxy), 41);
revoked.revoke();
var caught = false;
try { read(revoked.proxy); } catch (e) { caught = e instanceof TypeError; }
assertEq(caught, true);
// Mixed primitive/object input reaches the shared Ion GetProp proxy VM call.
Number.prototype.proxyMixed = 32;
target.proxyMixed = 31;
function shared(o) { return o.proxyMixed; }
for (var i = 0; i < 2000; i++)
    assertEq(shared(i & 1 ? 1 : proxy), i & 1 ? 32 : 31);
