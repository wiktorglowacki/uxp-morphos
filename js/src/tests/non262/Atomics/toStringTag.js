// |reftest| skip-if(!this.Atomics)

if (typeof Atomics === "object") {
    var desc = Object.getOwnPropertyDescriptor(Atomics, Symbol.toStringTag);
    assertEq(typeof desc, "object");
    assertEq(desc.value, "Atomics");
    assertEq(desc.writable, false);
    assertEq(desc.enumerable, false);
    assertEq(desc.configurable, true);
    assertEq(Atomics[Symbol.toStringTag], "Atomics");
    assertEq(Object.prototype.toString.call(Atomics), "[object Atomics]");
}

if (typeof reportCompare === "function")
    reportCompare(0, 0);
