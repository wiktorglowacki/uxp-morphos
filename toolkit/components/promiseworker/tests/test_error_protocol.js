/* Run with Node.js: exercise the production worker protocol and main decoder. */
"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const directory = path.resolve(__dirname, "..");

const workerContext = {
  module: {}, exports: {}, require() {}, importScripts() {}, StopIteration: {}
};
vm.runInNewContext(fs.readFileSync(path.join(directory, "worker/PromiseWorker.js"), "utf8"),
                   workerContext);

const mainSource = fs.readFileSync(path.join(directory, "PromiseWorker.jsm"), "utf8");
const start = mainSource.indexOf("const EXCEPTION_CONSTRUCTORS = {");
assert.notEqual(start, -1);
const end = mainSource.indexOf("\n};", start) + 3;
assert.ok(end > start);
const decoders = vm.runInNewContext(mainSource.slice(start, end) + "\nEXCEPTION_CONSTRUCTORS",
                                   {Error});

const worker = new workerContext.exports.AbstractWorker();
const replies = [];
worker.postMessage = message => replies.push(message);
worker.dispatch = (method, args) => {
  if (method === "fail")
    throw args[0];
  return args[0];
};

for (const useModuleMetadata of [false, true]) {
  const error = new Error("missing library sentinel");
  error.fileName = "worker.js";
  error.lineNumber = 17;
  error.stack = "Error: missing library sentinel\nworker.js:17";
  if (useModuleMetadata) {
    error.moduleName = "module.js";
    error.moduleStack = "Error: missing library sentinel\nmodule.js:17";
  }
  worker.handleMessage({data: {id: 10, fun: "fail", args: [error]}});
  const reply = replies.pop();
  assert.equal(reply.id, 10);
  assert.equal(reply.fail.exn, "Error");
  assert.equal(reply.fail.message, error.message);
  assert.equal(reply.fail.fileName, useModuleMetadata ? "module.js" : "worker.js");
  assert.equal(reply.fail.lineNumber, 17);
  assert.equal(reply.fail.stack, useModuleMetadata ? error.moduleStack : error.stack);
  const rejection = decoders[reply.fail.exn](reply.fail);
  assert.ok(rejection instanceof Error);
  assert.equal(rejection.message, error.message);
  assert.equal(rejection.stack, reply.fail.stack);

  // A failed request produces its own correlated reply and leaves the worker usable.
  worker.handleMessage({data: {id: 11, fun: "succeed", args: [42]}});
  const next = replies.pop();
  assert.equal(next.id, 11);
  assert.equal(next.ok, 42);
}

// Use the real OS.File constructors: their prototype chain inherits Error's
// constructor, while toMsg carries errno/path and the specialized error type.
const osfileDirectory = path.join(directory, "../osfile/modules");
const sharedSource = fs.readFileSync(path.join(osfileDirectory, "osfile_shared_allthreads.jsm"), "utf8");
const sharedStart = sharedSource.indexOf("function OSError(");
const sharedEnd = sharedSource.indexOf("exports.OSError = OSError;", sharedStart) +
                  "exports.OSError = OSError;".length;
const sharedContext = {exports: {}, Error};
vm.runInNewContext(sharedSource.slice(sharedStart, sharedEnd), sharedContext);
const unixSource = fs.readFileSync(path.join(osfileDirectory, "osfile_unix_allthreads.jsm"), "utf8");
const unixStart = unixSource.indexOf("var OSError = function OSError(");
const unixEnd = unixSource.indexOf("exports.Error = OSError;", unixStart) +
                "exports.Error = OSError;".length;
const unixContext = {
  exports: {}, SharedAll: sharedContext.exports, Const: {ENOENT: 2}
};
vm.runInNewContext(unixSource.slice(unixStart, unixEnd), unixContext);
const OSError = unixContext.exports.Error;
const osError = new OSError("open", 2, "RAM:missing");
assert.equal(osError.constructor.name, "Error");
osError.moduleName = "osfile.js";
osError.moduleStack = "open@osfile.js:7";
worker.handleMessage({data: {id: 12, fun: "fail", args: [osError]}});
const osReply = replies.pop();
assert.equal(osReply.id, 12);
assert.equal(osReply.fail.exn, "OS.File.Error");
assert.equal(osReply.fail.unixErrno, 2);
assert.equal(osReply.fail.path, "RAM:missing");
const osRejection = OSError.fromMsg(osReply.fail);
assert.ok(osRejection instanceof OSError);
assert.equal(osRejection.operation, "open");
assert.equal(osRejection.unixErrno, 2);
assert.equal(osRejection.path, "RAM:missing");
assert.equal(osRejection.becauseNoSuchFile, true);

console.log("PASS: plain Error replies, metadata, next request and OS.File.Error extension");
