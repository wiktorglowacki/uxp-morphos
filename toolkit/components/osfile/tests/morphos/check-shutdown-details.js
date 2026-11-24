"use strict";

// Run with Node: exercise the actual formatter without starting XPCOM.
const fs = require("fs");
const vm = require("vm");
const assert = require("assert");
const source = fs.readFileSync(__dirname + "/../../modules/osfile_async_front.jsm", "utf8");
const start = source.indexOf("  getDetails: function() {");
const end = source.indexOf("\n  }\n};", start);
assert(start >= 0 && end > start);
const body = source.slice(start, end + 4);

for (const [sent, received] of [
  [[0, "writeAtomic"], null],
  [undefined, [1560000000000, "read"]],
  [null, null],
  [[], []],
  [[1234567890000, "writeAtomic"], [1234567891000, "read"]],
]) {
  const debugging = {
    latestSent: sent, latestReceived: received,
    messagesSent: 5, messagesReceived: 4, messagesQueued: 7,
  };
  const snapshot = JSON.stringify(debugging);
  const getDetails = vm.runInNewContext("({" + body + "}).getDetails", {
    Scheduler: {Debugging: debugging}, SharedAll: {Config: {DEBUG: false}},
  });
  const first = getDetails(), second = getDetails();
  assert.strictEqual(JSON.stringify(debugging), snapshot);
  assert.strictEqual(JSON.stringify(first), JSON.stringify(second));
  for (const key of ["latestSent", "latestReceived"]) {
    const input = debugging[key];
    if (input && typeof input[0] == "number") {
      assert.strictEqual(first[key][0], new Date(input[0]).toString());
    } else {
      assert.deepStrictEqual(first[key], input);
    }
    if (input) assert.notStrictEqual(first[key], input);
  }
  assert.strictEqual(first.messagesSent, 5);
  assert.strictEqual(first.messagesReceived, 4);
  assert.strictEqual(first.messagesQueued, 7);
}
console.log("PASS: five shutdown-detail cases; timestamps and scheduler state preserved");
