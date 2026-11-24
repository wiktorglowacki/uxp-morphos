// %TypedArray%.prototype.sort with a comparator sorts a copy and writes it
// back: a comparator that throws leaves the array untouched, and elements
// the comparator calls equal keep their order.

const boom = { boom: true };

function testThrow(ctor, length, throwAt) {
    var source = [];
    for (var i = 0; i < length; i++)
        source.push((i * 37 + 11) % 101 - 50);
    var ta = new ctor(source);
    var before = Array.from(ta);

    var calls = 0, caught = null;
    try {
        ta.sort(function(x, y) {
            if (++calls >= throwAt)
                throw boom;
            return y - x;
        });
    } catch (e) {
        caught = e;
    }

    assertEq(caught, boom);
    assertEq(calls, throwAt);
    assertEq(ta.length, length);
    for (var i = 0; i < length; i++)
        assertEq(ta[i], before[i]);
}

for (let ctor of [Int8Array, Int16Array, Uint16Array, Int32Array, Float64Array, Float32Array]) {
    // Below and above the insertion sort and radix sort thresholds; first
    // call, an early call, a late call.
    for (let length of [2, 3, 17, 40, 200]) {
        testThrow(ctor, length, 1);
        if (length >= 17) {
            testThrow(ctor, length, 5);
            testThrow(ctor, length, length);
        }
    }
}

// The same on a wrapped array.
if (typeof newGlobal === "function") {
    let otherGlobal = newGlobal();
    let ta = new Int32Array([5, 3, 4, 1, 2, 9, 8, 7]);
    let calls = 0, caught = null;
    try {
        otherGlobal.Int32Array.prototype.sort.call(ta, function(x, y) {
            if (++calls >= 4)
                throw boom;
            return x - y;
        });
    } catch (e) {
        caught = e;
    }
    assertEq(caught, boom);
    assertEq(ta.join(), "5,3,4,1,2,9,8,7");
}

// Stability: sort by the last decimal digit only.
function testStable(ctor, length) {
    var ta = new ctor(length);
    for (var i = 0; i < length; i++)
        ta[i] = (i * 7) % 10 + 10 * (i % 12);
    var expected = [];
    for (var digit = 0; digit < 10; digit++) {
        for (var i = 0; i < length; i++) {
            if (ta[i] % 10 === digit)
                expected.push(ta[i]);
        }
    }

    ta.sort((x, y) => x % 10 - y % 10);

    for (var i = 0; i < length; i++)
        assertEq(ta[i], expected[i]);
}

for (let ctor of [Int8Array, Int16Array, Uint16Array, Int32Array, Float64Array, Float32Array]) {
    for (let length of [10, 23, 24, 200, 1000])
        testStable(ctor, length);
}

// A comparator that always answers NaN, or 0, changes nothing.
{
    let source = [2112, 42, 1111, 34, -7, 0, 5];
    let ta = new Int32Array(source);
    ta.sort(() => NaN);
    assertEq(ta.join(), source.join());
    ta.sort(() => 0);
    assertEq(ta.join(), source.join());
}

// The result is still sorted, with -0 and NaN where the comparator puts them.
{
    let ta = new Float64Array([3, NaN, -0, 0, -Infinity, 1.5, Infinity, -2]);
    ta.sort((x, y) => (x !== x) - (y !== y) || x - y || Object.is(y, -0) - Object.is(x, -0));
    let expected = [-Infinity, -2, -0, 0, 1.5, 3, Infinity, NaN];
    for (let i = 0; i < expected.length; i++)
        assertEq(ta[i], expected[i]);
}

if (typeof reportCompare === "function")
    reportCompare(true, true);
