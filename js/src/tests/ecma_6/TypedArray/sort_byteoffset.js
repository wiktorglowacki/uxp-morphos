// Float32Array.prototype.sort() without a comparator takes the radix path
// from 128 elements on and reads the elements through an Int32Array. That
// view has to cover exactly the sorted array, not the start of its buffer.

function numericOrder(x, y) {
    if (Object.is(x, y))
        return 0;
    if (x !== x)
        return 1;
    if (y !== y)
        return -1;
    if (x < y)
        return -1;
    if (x > y)
        return 1;
    return Object.is(x, -0) ? -1 : 1;
}

function fill(view) {
    var seed = 12345;
    for (var i = 0; i < view.length; i++) {
        seed = (Math.imul(seed, 1103515245) + 12345) & 0x7fffffff;
        view[i] = (seed / 0x7fffffff - 0.5) * 1e6;
    }
    view[3] = -0;
    view[4] = 0;
    view[5] = Infinity;
    view[6] = -Infinity;
    view[7] = NaN;
}

function sameValues(actual, expected) {
    assertEq(actual.length, expected.length);
    for (var i = 0; i < actual.length; i++)
        assertEq(actual[i], expected[i]);
}

// A view of 1000 elements with two guard elements on either side.
function testOffsetView(sort) {
    const N = 1000;
    var buffer = new ArrayBuffer((N + 4) * 4);
    var all = new Float32Array(buffer);
    var view = new Float32Array(buffer, 8, N);
    all[0] = 9;
    all[1] = 8;
    all[N + 2] = 7;
    all[N + 3] = 6;
    fill(view);
    var expected = Array.from(view).sort(numericOrder);

    assertEq(sort(view), view);

    sameValues(view, expected);
    assertEq(all[0], 9);
    assertEq(all[1], 8);
    assertEq(all[N + 2], 7);
    assertEq(all[N + 3], 6);
}
testOffsetView(view => view.sort());
testOffsetView(view => view.sort(undefined));

// The same through another global's sort (the array is then a wrapper), and
// on an array that belongs to another global.
if (typeof newGlobal === "function") {
    var otherGlobal = newGlobal();
    testOffsetView(view => otherGlobal.Float32Array.prototype.sort.call(view));

    var otherBuffer = new otherGlobal.ArrayBuffer(1004 * 4);
    var otherAll = new otherGlobal.Float32Array(otherBuffer);
    var otherView = new otherGlobal.Float32Array(otherBuffer, 8, 1000);
    otherAll[1] = 8;
    otherAll[1002] = 7;
    fill(otherView);
    var otherExpected = Array.from(otherView).sort(numericOrder);
    Float32Array.prototype.sort.call(otherView);
    sameValues(otherView, otherExpected);
    assertEq(otherAll[1], 8);
    assertEq(otherAll[1002], 7);
}

// A buffer whose length is not a multiple of four bytes.
{
    let buffer = new ArrayBuffer(200 * 4 + 3);
    let view = new Float32Array(buffer, 0, 200);
    let tail = new Uint8Array(buffer, 800);
    tail.set([1, 2, 3]);
    fill(view);
    let expected = Array.from(view).sort(numericOrder);
    view.sort();
    sameValues(view, expected);
    sameValues(tail, [1, 2, 3]);

    let shifted = new Float32Array(buffer, 4, 199);
    fill(shifted);
    let first = new Float32Array(buffer, 0, 1);
    first[0] = 42;
    expected = Array.from(shifted).sort(numericOrder);
    shifted.sort();
    sameValues(shifted, expected);
    assertEq(first[0], 42);
    sameValues(tail, [1, 2, 3]);
}

// NaNs with the sign bit set sort last like every other NaN, on the radix
// path (200 elements) and below it (8 elements).
for (let length of [8, 200]) {
    let floats = new Float32Array(length);
    let bits = new Uint32Array(floats.buffer);
    for (let i = 0; i < length; i++)
        floats[i] = length - i;
    bits[0] = 0xFFC00000;   // negative quiet NaN
    bits[1] = 0xFF800001;   // negative signalling NaN
    bits[2] = 0x7FC00000;   // positive quiet NaN
    floats[3] = -Infinity;
    floats[4] = Infinity;
    floats[5] = -0;
    floats[6] = 0;

    floats.sort();

    assertEq(floats[0], -Infinity);
    assertEq(floats[1], -0);
    assertEq(floats[2], 0);
    assertEq(floats[length - 4], Infinity);
    for (let i = length - 3; i < length; i++)
        assertEq((bits[i] & 0x7FFFFFFF) > 0x7F800000, true);
    for (let i = 0; i < length - 3; i++)
        assertEq((bits[i] & 0x7FFFFFFF) > 0x7F800000, false);
}

if (typeof reportCompare === "function")
    reportCompare(true, true);
