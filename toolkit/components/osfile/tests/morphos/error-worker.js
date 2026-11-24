/* A real PromiseWorker error must reject its request and keep the worker usable. */
importScripts("resource://gre/modules/workers/require.js");
var PromiseWorker = require("resource://gre/modules/workers/PromiseWorker.js");
var worker = new PromiseWorker.AbstractWorker();
worker.dispatch = function(method, args) {
  if (method == "fail") throw new Error("shutdown sentinel " + args[0]);
  if (method == "echo") return args[0];
  throw new Error("Unknown test method");
};
worker.postMessage = function(message) { self.postMessage(message); };
self.onmessage = function(event) { worker.handleMessage(event); };
