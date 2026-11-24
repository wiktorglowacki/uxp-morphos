// |reftest| skip-if(!this.SharedArrayBuffer || !this.serialize || !this.deserialize)

if (typeof SharedArrayBuffer === "function" && typeof serialize === "function" &&
    typeof deserialize === "function") {
    for (var length of [0, 4]) {
        for (var growable of [false, true]) {
            if (growable && typeof SharedArrayBuffer.prototype.grow !== "function")
                continue;
            var source = growable
                         ? new SharedArrayBuffer(length, {maxByteLength: 8})
                         : new SharedArrayBuffer(length);
            var alias = deserialize(serialize(source));
            assertEq(source === alias, false);
            source.constructor = {
                [Symbol.species]: function() {
                    if (growable)
                        source.grow(8);
                    return alias;
                }
            };
            assertThrowsInstanceOf(() => source.slice(0), TypeError);

            var source = new SharedArrayBuffer(length);
            var distinct = new SharedArrayBuffer(length);
            source.constructor = {[Symbol.species]: function() { return distinct; }};
            if (length > 0)
                new Uint8Array(source)[0] = 37;
            assertEq(source.slice(0), distinct);
            if (length > 0)
                assertEq(new Uint8Array(distinct)[0], 37);
        }
    }

    if (typeof newGlobal === "function") {
        var other = newGlobal();
        var wrapped = new other.SharedArrayBuffer(4);
        var source = deserialize(serialize(wrapped));
        source.constructor = {[Symbol.species]: function() { return wrapped; }};
        assertThrowsInstanceOf(() => source.slice(0), TypeError);
    }
}

if (typeof reportCompare === "function")
    reportCompare(0, 0);
