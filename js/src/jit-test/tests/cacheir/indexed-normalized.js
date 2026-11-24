function read(object, index) { return object[index]; }
var array = [11, 23, 37];
for (var i = 0; i < 100; i++) {
    assertEq(read(array, "1"), 23);
    assertEq(read(array, Math.sqrt(1)), 23);
    assertEq(read(array, "8"), undefined);
}
array["01"] = 41;
array["-0"] = 43;
array[-1] = 47;
assertEq(read(array, "01"), 41);
assertEq(read(array, "-0"), 43);
assertEq(read(array, -0), 11);
assertEq(read(array, -1), 47);
assertEq(read(array, 0.5), undefined);
assertEq(read(array, NaN), undefined);
assertEq(read(array, Infinity), undefined);
var object = {"2147483647": 53, "2147483648": 59, "4294967295": 61};
for (var key in object) assertEq(read(object, key), object[key]);
var view = new Uint32Array([67, 4000000000]);
for (var i = 0; i < 100; i++) assertEq(read(view, "1"), 4000000000);
assertEq(read(view, "-0"), undefined);
assertEq(read(view, "2147483648"), undefined);
function args(index, value) { var object = arguments; return object[index]; }
for (var i = 0; i < 100; i++) assertEq(args("1", 71), 71);
