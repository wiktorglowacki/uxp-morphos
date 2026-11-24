function read(object, index) { return object[index]; }
var proto = [];
var array = [11, , 31];
Object.setPrototypeOf(array, proto);
for (var i = 0; i < 100; i++) {
    assertEq(read(array, 1), undefined);
    assertEq(read(array, 8), undefined);
}
proto[1] = 47;
assertEq(read(array, 1), 47);
delete proto[1];
assertEq(read(array, 1), undefined);
Object.defineProperty(proto, "1", {get: function() { return 53; }, configurable: true});
assertEq(read(array, 1), 53);
delete proto[1];
Object.setPrototypeOf(array, {1: 61});
assertEq(read(array, 1), 61);
array[1] = 67;
assertEq(read(array, 1), 67);
array[-1] = 71;
assertEq(read(array, -1), 71);
var proxy = new Proxy({}, {get: function(o, k) { return k === "1" ? 79 : undefined; }});
Object.setPrototypeOf(array, proxy);
delete array[1];
assertEq(read(array, 1), 79);
