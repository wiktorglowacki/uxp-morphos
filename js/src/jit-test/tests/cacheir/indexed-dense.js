function read(array, index) { return array[index]; }
var array = [13, 27, 49];
for (var i = 0; i < 100; i++) assertEq(read(array, 1), 27);
array[1] = 31;
assertEq(read(array, 1), 31);
delete array[1];
assertEq(read(array, 1), undefined);
array.length = 0;
assertEq(read(array, 2), undefined);
var proto = { 1: 59 };
array = [13, , 49];
Object.setPrototypeOf(array, proto);
assertEq(read(array, 1), 59);
array[1] = 67;
assertEq(read(array, 1), 67);
for (var index of [-1, 3, 2147483647]) assertEq(read(array, index), undefined);
function unboxed(i) { return ["a", "b", "c"][i]; }
for (var i = 0; i < 100; i++) assertEq(unboxed(i % 3), "abc"[i % 3]);
