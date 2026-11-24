// |reftest| skip-if(!ArrayBuffer.prototype.resize)

if (typeof ArrayBuffer.prototype.resize === "function") {
    for (var tracking of [false, true]) {
        for (var phase of ["length", "element"]) {
            var buffer = new ArrayBuffer(8, {maxByteLength: 16});
            var target = tracking ? new Uint8Array(buffer) : new Uint8Array(buffer, 0, 8);
            var reads = [];
            target.set({
                get length() {
                    if (phase === "length")
                        buffer.resize(0);
                    return 2;
                },
                get 0() {
                    reads.push(0);
                    if (phase === "element")
                        buffer.resize(0);
                    return 17;
                },
                get 1() {
                    reads.push(1);
                    buffer.resize(8);
                    return 19;
                }
            }, 4);
            assertEq(reads.join(","), "0,1");
            assertEq(target[4], 0);
            assertEq(target[5], 19);
        }
    }
}

if (typeof SharedArrayBuffer === "function" &&
    typeof SharedArrayBuffer.prototype.grow === "function") {
    var buffer = new SharedArrayBuffer(8, {maxByteLength: 16});
    var target = new Uint8Array(buffer);
    var read = false;
    assertThrowsInstanceOf(() => target.set({
        get length() { buffer.grow(16); return 10; },
        get 0() { read = true; return 1; }
    }), RangeError);
    assertEq(buffer.byteLength, 16);
    assertEq(read, false);
}

if (typeof BigInt64Array === "function") {
    var target = new BigInt64Array(2);
    target.set([1n, -2n]);
    assertEq(target[0], 1n);
    assertEq(target[1], -2n);
    target.set(new BigInt64Array([3n]), 1);
    assertEq(target[1], 3n);
}

if (typeof reportCompare === "function")
    reportCompare(0, 0);
