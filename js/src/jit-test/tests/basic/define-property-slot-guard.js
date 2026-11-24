// Descriptor fields must be read in order and rechecked after getters.
var events = [], proto = {writable: true};
var descriptor = {value: 1, writable: false, configurable: true};
Object.defineProperty(descriptor, "enumerable", {get: function() {
  events.push("enumerable");
  descriptor.value = 42;
  delete descriptor.writable;
  Object.setPrototypeOf(descriptor, proto);
  return true;
}});
var target = {};
Object.defineProperty(target, "x", descriptor);
var result = Object.getOwnPropertyDescriptor(target, "x");
assertEq(events.join(","), "enumerable");
assertEq(result.value, 42);
assertEq(result.writable, true);
assertEq(result.enumerable, true);
assertEq(result.configurable, true);

// Present undefined and absent have different effects on redefinition.
Object.defineProperty(target, "y", {value: 7, writable: true, configurable: true});
Object.defineProperty(target, "y", {});
assertEq(Object.getOwnPropertyDescriptor(target, "y").writable, true);
Object.defineProperty(target, "y", {writable: undefined});
assertEq(Object.getOwnPropertyDescriptor(target, "y").writable, false);

// Proxy traps must retain their original order.
events = [];
var proxy = new Proxy({value: 9, writable: true}, {
  has: function(t, p) { events.push("has " + p); return p in t; },
  get: function(t, p) { events.push("get " + p); return t[p]; }
});
assertEq(Reflect.defineProperty(target, "z", proxy), true);
assertEq(target.z, 9);
assertEq(events.join(","),
         "has enumerable,has configurable,has value,get value,has writable,get writable,has get,has set");

var accessorTarget = {};
Object.defineProperty(accessorTarget, "v", {get: undefined, configurable: true});
var accessorDesc = Object.getOwnPropertyDescriptor(accessorTarget, "v");
assertEq("get" in accessorDesc, true);
assertEq(accessorDesc.get, undefined);
assertEq("value" in accessorDesc, false);
