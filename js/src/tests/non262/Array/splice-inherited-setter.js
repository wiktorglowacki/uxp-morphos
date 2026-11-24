var calls = 0;
var prototype = Object.create(Array.prototype);
Object.defineProperty(prototype, 1, {
    set(value) { calls++; },
    configurable: true
});

for (var array of [[11], []]) {
    Object.setPrototypeOf(array, prototype);
    calls = 0;
    array.splice(1, 0, 29, 31);
    assertEq(calls, 1);
    assertEq(Object.prototype.hasOwnProperty.call(array, 1), false);
    assertEq(array.length, array[0] === 11 ? 3 : 2);
}

var array = Object.setPrototypeOf([11, 22], prototype);
calls = 0;
array.splice(1, 0, 29);
assertEq(calls, 0);
assertEq(array[1], 29);
assertEq(array[2], 22);

Object.defineProperty(prototype, 1, {set: undefined});
var array = Object.setPrototypeOf([11], prototype);
var caught = null;
try {
    array.splice(1, 0, 29);
} catch (error) {
    caught = error;
}
assertEq(caught instanceof TypeError, true);

Object.defineProperty(prototype, 1, {set(value) { calls++; }});
for (var method of ["push", "unshift"]) {
    var array = Object.setPrototypeOf([11], prototype);
    calls = 0;
    array[method](29);
    assertEq(calls, 1);
    assertEq(Object.prototype.hasOwnProperty.call(array, 1), false);
    assertEq(array.length, 2);
}

var array = Object.setPrototypeOf([undefined, , 3], prototype);
calls = 0;
array.sort();
assertEq(calls, 1);
assertEq(array[0], 3);
assertEq(Object.prototype.hasOwnProperty.call(array, 1), false);
assertEq(array[2], undefined);

var prototype = Object.create(Array.prototype);
Object.defineProperty(prototype, 0, {set(value) { calls++; }});
for (var method of ["shift", "reverse"]) {
    var array = Object.setPrototypeOf([, 4], prototype);
    calls = 0;
    array[method]();
    assertEq(calls, 1);
    assertEq(Object.prototype.hasOwnProperty.call(array, 0), false);
}

for (var array of [Object.freeze([11]), Object.defineProperty([11], "length", {writable: false})]) {
    var caught = null;
    try {
        array.splice(1, 0, 29);
    } catch (error) {
        caught = error;
    }
    assertEq(caught instanceof TypeError, true);
    assertEq(array.length, 1);
    assertEq(array[0], 11);
}

var writes = [];
var array = new Proxy([11], {
    set(target, key, value, receiver) {
        writes.push(key);
        return Reflect.set(target, key, value, receiver);
    }
});
array.splice(1, 0, 29);
assertEq(writes.join(","), "1,length");
assertEq(array[1], 29);

if (typeof reportCompare === "function")
    reportCompare(0, 0);
