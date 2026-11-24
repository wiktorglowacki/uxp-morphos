// Large function scopes are looked up repeatedly while lazy closures compile.
function make(strict, parameters) {
    var declarations = [], reads = [];
    for (var i = 0; i < 200; i++) {
        declarations.push('v' + i + '=' + i);
        reads.push('v' + i);
    }
    var body = (strict ? '"use strict";' : '') +
        'var ' + declarations.join(',') + ';' +
        'return [function(){return ' + reads.join('+') + ';},' +
        'function(){v199++; return v0+v199;},' +
        'function(){return typeof missingOuterName;},' +
        'function(){return v0+v199;}];';
    return Function(parameters, body);
}

for (var strict of [false, true]) {
    var closures = make(strict, 'p')(1);
    assertEq(isLazyFunction(closures[0]), true);
    assertEq(closures[0](), 19900);
    if (typeof startgc === 'function')
        startgc(1);
    assertEq(closures[1](), 200);
    assertEq(closures[1](), 201);
    assertEq(closures[2](), 'undefined');
    gc();
    assertEq(closures[0](), 19902);
    assertEq(closures[3](), 201);
    closures = null;
    gc();
    var fresh = make(strict, 'p')(1);
    assertEq(fresh[0](), 19900);
    assertEq(fresh[1](), 200);
}

// The enclosing function has many bindings even when few are captured.
var bindings = [];
for (var i = 0; i < 200; i++)
    bindings.push('v' + i + '=' + i);
var partial = Function('var ' + bindings.join(',') +
    ';return function(){return v190+v191+v192+v193;};')();
assertEq(isLazyFunction(partial), true);
assertEq(partial(), 766);

// Names absent from a cached large scope must still resolve beyond it.
var scopeCacheGlobal = 17;
var nested = Function('outerValue',
    'return function(){var ' + bindings.join(',') +
    ';return function(){return [' +
    Array.from({length: 200}, (_, i) => 'v' + i).join('+') +
    '+outerValue+scopeCacheGlobal, typeof scopeCacheMissing];};};')(11)();
assertEq(isLazyFunction(nested), true);
var nestedResult = nested();
assertEq(nestedResult[0], 19928);
assertEq(nestedResult[1], 'undefined');

// Sloppy duplicate parameters must resolve to the last argument.
var duplicate = Function('a,a', 'var ' +
    Array.from({length: 200}, (_, i) => 'v' + i + '=' + i).join(',') +
    ';return function(){return a+' +
    Array.from({length: 200}, (_, i) => 'v' + i).join('+') + ';};');
assertEq(duplicate(2, 7)(), 19907);

// Name lookup must still stop at a dynamic environment.
var dynamic = Function('var v0=7; return function(obj){ with(obj) { return v0; } };')();
assertEq(dynamic({v0: 19}), 19);
assertEq(dynamic({}), 7);
