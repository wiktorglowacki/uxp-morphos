function firstValue(value) {
  return Array.prototype.values.call(value).next().value;
}

// Warm the native-array path before exercising the generic fallbacks.
for (var i = 0; i < 3000; ++i)
  assertEq(firstValue([7, 8]), 7);

var typed = new Uint8Array([21, 22]);
Object.defineProperty(typed, "length", {value: 0});
assertEq(firstValue(typed), 21);

var reads = 0;
var proxy = new Proxy([9, 10], {
  get(target, name, receiver) {
    if (name === "length") ++reads;
    return Reflect.get(target, name, receiver);
  }
});
assertEq(firstValue(proxy), 9);
assertEq(reads, 1);
for (var j = 0; j < 2000; ++j) {
  assertEq(firstValue([7, 8]), 7);
  assertEq(firstValue(typed), 21);
  assertEq(firstValue(proxy), 9);
}
assertEq(reads, 2001);

var array = [1];
var iterator = array.values();
assertEq(iterator.next().value, 1);
array.push(2);
assertEq(iterator.next().value, 2);
assertEq(iterator.next().done, true);
array.push(3);
assertEq(iterator.next().done, true);

var foreign = newGlobal();
assertEq(firstValue(foreign.eval("[4, 5]")), 4);
assertEq(firstValue(foreign.eval("new Uint8Array([6, 7])")), 6);
