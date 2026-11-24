var nameGlobal = 17;
let nameLexical = 19;
function globalRead() { return nameGlobal + nameLexical; }
function environmentReader(value) {
    eval('');
    return function() { eval(''); return value; };
}
var environmentRead = environmentReader(23);
function tdzRead(early) {
    eval('');
    function read() { eval(''); return value; }
    if (early) return read();
    let value = 29;
    return read();
}
for (var i = 0; i < 3000; i++) {
    assertEq(globalRead(), 36);
    assertEq(environmentRead(), 23);
    assertEq(tdzRead(false), 29);
    assertEq(typeof cacheIRMissingName, 'undefined');
}
var threw = false;
try { tdzRead(true); } catch (error) { threw = error instanceof ReferenceError; }
assertEq(threw, true);
threw = false;
try { cacheIRMissingName; } catch (error) { threw = error instanceof ReferenceError; }
assertEq(threw, true);
var holder = {value: 31};
function withRead() { with (holder) { return value; } }
for (var i = 0; i < 1000; i++) assertEq(withRead(), 31);
holder.value = 37;
assertEq(withRead(), 37);
var getterCalls = 0, nameGlobalObject = this;
Object.defineProperty(this, 'nameGetter', {get: function() {
    assertEq(this, nameGlobalObject);
    assertEq(arguments.length, 0);
    getterCalls++;
    return 41;
}, configurable: true});
function getterRead() { return nameGetter; }
for (var i = 0; i < 1000; i++) assertEq(getterRead(), 41);
assertEq(getterCalls, 1000);
delete this.nameGetter;
var nameModule = parseModule("let value = 43; function read() { eval(''); return value; } for (var i = 0; i < 2000; i++) assertEq(read(), 43);");
nameModule.declarationInstantiation();
nameModule.evaluation();
