// |reftest| skip-if(!this.SharedArrayBuffer || !this.Atomics)

if (typeof SharedArrayBuffer === "function" && typeof Atomics === "object") {
    var array = new Int32Array(new SharedArrayBuffer(8));
    var operations = [
        [function(i) { return Atomics.load(array, i); }, 7],
        [function(i) { return Atomics.store(array, i, 13); }, 13],
        [function(i) { return Atomics.exchange(array, i, 13); }, 7],
        [function(i) { return Atomics.compareExchange(array, i, 7, 13); }, 7],
        [function(i) { return Atomics.add(array, i, 2); }, 7],
        [function(i) { return Atomics.sub(array, i, 2); }, 7],
        [function(i) { return Atomics.and(array, i, 2); }, 7],
        [function(i) { return Atomics.or(array, i, 2); }, 7],
        [function(i) { return Atomics.xor(array, i, 2); }, 7]
    ];
    if (typeof Atomics.notify === "function")
        operations.push([function(i) { return Atomics.notify(array, i, 0); }, 0]);
    if (typeof Atomics.wake === "function")
        operations.push([function(i) { return Atomics.wake(array, i, 0); }, 0]);
    if (typeof Atomics.waitAsync === "function") {
        operations.push([function(i) {
            var result = Atomics.waitAsync(array, i, 99, 0);
            assertEq(result.async, false);
            return result.value;
        }, "not-equal"]);
    }

    for (var operation of operations) {
        for (var index of [undefined, NaN, -0, -0.5, 0.75, "0.75", null]) {
            array[0] = 7;
            array[1] = 11;
            assertEq(operation[0](index), operation[1]);
            assertEq(array[1], 11);
        }
        var conversions = 0;
        array[0] = 7;
        assertEq(operation[0]({valueOf() { conversions++; return 0.75; }}), operation[1]);
        assertEq(conversions, 1);

        for (var index of [-1, -Infinity, Infinity, 2, 2 ** 53]) {
            var caught = null;
            try {
                operation[0](index);
            } catch (error) {
                caught = error;
            }
            assertEq(caught instanceof RangeError, true);
        }
    }
    array[1] = 11;
    assertEq(Atomics.load(array, 1.75), 11);
}

if (typeof reportCompare === "function")
    reportCompare(0, 0);
