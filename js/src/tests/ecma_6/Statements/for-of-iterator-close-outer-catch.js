// IteratorClose abrupt completion must propagate to the enclosing catch.
var returned = 0;
var marker = {source: "iterator.return"};
var iterable = {};
iterable[Symbol.iterator] = function() {
  return {
    next: function() { return {value: 1, done: false}; },
    return: function() { ++returned; throw marker; }
  };
};
var localCaught = false;
try {
  for (var item of iterable) break;
} catch (error) {
  if (error !== marker) throw error;
  localCaught = true;
}
if (!localCaught || returned !== 1) throw Error("catch/close mismatch");
if (typeof print === "function") print("PASS inline IteratorClose catch");
else console.log("PASS inline IteratorClose catch");

// A later sibling catch is not active at the close's bytecode position.
var selectedCatch = "none";
try {
  for (var item of iterable) break;
  try {
    throw "unreachable sibling";
  } catch (error) {
    selectedCatch = "sibling";
  }
} catch (error) {
  if (error !== marker) throw error;
  selectedCatch = "outer";
}
if (selectedCatch !== "outer") throw Error("inactive sibling catch intercepted close");

// Nor should closing execute a later sibling finally block.
var siblingFinally = false;
try {
  for (var item of iterable) break;
  try {} finally { siblingFinally = true; }
} catch (error) {
  if (error !== marker) throw error;
}
if (siblingFinally) throw Error("inactive sibling finally executed during close");
