// Exercise the boxed receiver and aliased receiver/key paths in both IC engines.
function readName(value) { return value.cacheIRBoxed; }
function readElement(value, key) { return value[key]; }
function readAlias(value) { return value[value]; }
var symbol = Symbol('boxed');
var bigint = BigInt(37);
var prototypes = [String.prototype, Number.prototype, Boolean.prototype,
                  Symbol.prototype, BigInt.prototype];
try {
    for (var i = 0; i < prototypes.length; i++)
        Object.defineProperty(prototypes[i], 'cacheIRBoxed', {value: i + 11, configurable: true});
    var object = {cacheIRBoxed: 23};
    var values = ['abc', 37, true, symbol, bigint, object];
    var expected = [11, 12, 13, 14, 15, 23];
    var alias = {'[object Object]': 29};
    for (var i = 0; i < 20000; i++) {
        var n = i % values.length;
        assertEq(readName(values[n]), expected[n]);
        assertEq(readElement(values[n], 'cacheIRBoxed'), expected[n]);
        assertEq(readAlias(alias), 29);
        assertEq(readElement('abc', i % 3), 'abc'[i % 3]);
    }
    for (var value of [null, undefined]) {
        var threw = false;
        try { readName(value); } catch (error) { threw = error instanceof TypeError; }
        assertEq(threw, true);
        threw = false;
        try { readElement(value, 'cacheIRBoxed'); } catch (error) { threw = error instanceof TypeError; }
        assertEq(threw, true);
    }
    var keyCalls = 0;
    var key = {[Symbol.toPrimitive]: function() { keyCalls++; return symbol; }};
    object[symbol] = 41;
    for (var i = 0; i < 100; i++)
        assertEq(readElement(object, key), 41);
    assertEq(keyCalls, 100);
} finally {
    for (var prototype of prototypes)
        delete prototype.cacheIRBoxed;
}
