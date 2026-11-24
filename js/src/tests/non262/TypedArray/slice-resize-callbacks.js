// |reftest| skip-if(!ArrayBuffer.prototype.resize)

if (typeof ArrayBuffer.prototype.resize === "function") {
    for (var phase of ["start", "end", "species"]) {
        var buffer = new ArrayBuffer(8, {maxByteLength: 16});
        var array = new Uint8Array(buffer, 0, 8);
        var start = 0, end = 1;
        if (phase === "start")
            start = {valueOf() { buffer.resize(0); return 0; }};
        if (phase === "end")
            end = {valueOf() { buffer.resize(0); return 1; }};
        if (phase === "species") {
            array.constructor = {
                [Symbol.species]: function(length) {
                    buffer.resize(0);
                    return new Uint8Array(length);
                }
            };
        }
        assertThrowsInstanceOf(() => array.slice(start, end), TypeError);
    }

    var buffer = new ArrayBuffer(4, {maxByteLength: 8});
    var array = new Uint8Array(buffer);
    array.set([1, 2, 3, 4]);
    var result = array.slice({valueOf() { buffer.resize(8); return 1; }}, 3);
    assertEq(result.length, 2);
    assertEq(result[0], 2);
    assertEq(result[1], 3);
}

if (typeof reportCompare === "function")
    reportCompare(0, 0);
