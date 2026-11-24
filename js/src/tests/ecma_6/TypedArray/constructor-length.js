var BUGNUMBER = 1317306;
var summary = "%TypedArray%.length is zero in ES2016";

print(BUGNUMBER + ": " + summary);

var TypedArray = Object.getPrototypeOf(Int8Array);
var desc = Object.getOwnPropertyDescriptor(TypedArray, "length");
assertEq(desc.value, 0);
assertEq(desc.writable, false);
assertEq(desc.enumerable, false);
assertEq(desc.configurable, true);

// Concrete typed array constructors still accept three arguments.
assertEq(Int8Array.length, 3);
assertEq(Float64Array.length, 3);

if (typeof reportCompare === "function")
    reportCompare(true, true);
