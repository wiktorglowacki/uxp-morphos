var symbol = Symbol("indexed proxy");
var target = {0: 17, 1: 23, "01": 29, "undefined": 31, "null": 37, "true": 41};
target[symbol] = 43;
var traps = 0;
var proxy = new Proxy(target, {get: function(object, key, receiver) {
    assertEq(receiver, proxy);
    assertJitStackInvariants();
    if (++traps % 50 === 0) gc();
    return Reflect.get(object, key, receiver);
}});
function read(object, key) { return object[key]; }
var keys = [0, 1, "01", undefined, null, true, symbol, BigInt(1)];
var expected = [17, 23, 29, 31, 37, 41, 43, 23];
for (var i = 0; i < 300; i++) assertEq(read(proxy, keys[i % keys.length]), expected[i % keys.length]);
var conversions = 0;
var key = {[Symbol.toPrimitive]: function() { conversions++; gc(); return symbol; }};
for (var i = 0; i < 100; i++) assertEq(read(proxy, key), 43);
assertEq(conversions, 100);
var bad = {[Symbol.toPrimitive]: function() { throw 47; }};
for (var i = 0; i < 100; i++) {
    var caught = 0;
    try { read(proxy, bad); } catch (error) { caught = error; }
    assertEq(caught, 47);
}
var revocable = Proxy.revocable(target, {});
for (var i = 0; i < 100; i++) assertEq(read(revocable.proxy, 1), 23);
revocable.revoke();
var threw = false;
try { read(revocable.proxy, 1); } catch (error) { threw = error instanceof TypeError; }
assertEq(threw, true);
var conversionThrew = false;
try { read(revocable.proxy, bad); } catch (error) { conversionThrew = error === 47; }
assertEq(conversionThrew, true);
