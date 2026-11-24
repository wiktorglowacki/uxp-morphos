function read(view, index) { return view[index]; }
for (var Constructor of [Int8Array, Uint8Array, Uint8ClampedArray, Int16Array,
                         Uint16Array, Int32Array, Uint32Array, Float32Array, Float64Array]) {
    var view = new Constructor([13, 27, 49]);
    for (var i = 0; i < 100; i++) assertEq(read(view, 1), 27);
    view[1] = 31;
    assertEq(read(view, 1), 31);
    assertEq(read(view, -1), undefined);
    assertEq(read(view, 3), undefined);
    assertEq(read(view, 0.5), undefined);
}
var unsigned = new Uint32Array([13]);
for (var i = 0; i < 100; i++) assertEq(read(unsigned, 0), 13);
unsigned[0] = 4000000000;
assertEq(read(unsigned, 0), 4000000000);
var storage = new ArrayBuffer(8, {maxByteLength: 16});
var fixed = new Uint8Array(storage, 0, 8);
var tracking = new Uint8Array(storage);
var normal = new Uint8Array(8);
normal[5] = 17;
fixed[5] = 29;
for (var i = 0; i < 100; i++) {
    assertEq(read(normal, 5), 17);
    assertEq(read(fixed, 5), 29);
    assertEq(read(tracking, 5), 29);
}
storage.resize(4);
assertEq(read(fixed, 0), undefined);
assertEq(read(tracking, 5), undefined);
storage.resize(16);
tracking[12] = 43;
assertEq(read(tracking, 12), 43);
assertEq(read(fixed, 5), 0);
var detached = new Uint8Array([71, 73]);
for (var i = 0; i < 100; i++) assertEq(read(detached, 1), 73);
detachArrayBuffer(detached.buffer);
assertEq(read(detached, 1), undefined);
for (var Constructor of [BigInt64Array, BigUint64Array]) {
    var big = new Constructor([BigInt(79)]);
    for (var i = 0; i < 100; i++) assertEq(read(big, 0), BigInt(79));
}
var ArrayType = TypedObject.uint32.array(3);
var typed = new ArrayType([13, 27, 4000000000]);
for (var i = 0; i < 100; i++) {
    assertEq(read(typed, 1), 27);
    assertEq(read(typed, 2), 4000000000);
}
var shared = new SharedArrayBuffer(4, {maxByteLength: 8});
var sharedFixed = new Uint8Array(shared, 0, 4);
var sharedTracking = new Uint8Array(shared);
sharedFixed[1] = 83;
for (var i = 0; i < 100; i++) {
    assertEq(read(sharedFixed, 1), 83);
    assertEq(read(sharedTracking, 1), 83);
}
shared.grow(8);
sharedTracking[6] = 89;
assertEq(read(sharedTracking, 6), 89);
assertEq(read(sharedFixed, 6), undefined);
