function interfaceChecks(global) {
  var rows = [];
  function check(pass, message) { rows.push({pass: !!pass, message: message}); }
  ["CloseEvent", "ErrorEvent", "ProgressEvent", "FileList"].forEach(function(name) {
    check(typeof global[name] === "function", name + " is exposed");
  });
  try {
    var close = new global.CloseEvent("close", {wasClean: true, code: 1000, reason: "done", bubbles: true});
    check(close instanceof global.Event && close instanceof global.CloseEvent, "CloseEvent prototype chain");
    check(close.wasClean && close.code === 1000 && close.reason === "done" && close.bubbles, "CloseEvent dictionary values");
    var errorObject = {marker: 17};
    var error = new global.ErrorEvent("error", {message: "failed", filename: "test.js", lineno: 7, colno: 3, error: errorObject});
    check(error instanceof global.Event && error instanceof global.ErrorEvent, "ErrorEvent prototype chain");
    check(error.message === "failed" && error.filename === "test.js" && error.lineno === 7 && error.colno === 3 && error.error === errorObject,
          "ErrorEvent dictionary values and same error object");
    var progress = new global.ProgressEvent("progress", {lengthComputable: true, loaded: 5, total: 9});
    check(progress instanceof global.Event && progress instanceof global.ProgressEvent, "ProgressEvent prototype chain");
    check(progress.lengthComputable && progress.loaded === 5 && progress.total === 9, "ProgressEvent dictionary values");
    check(!new global.CloseEvent("close").wasClean && new global.CloseEvent("close").reason === "", "CloseEvent defaults");
    check(new global.ErrorEvent("error").error === null && new global.ErrorEvent("error").message === "", "ErrorEvent defaults");
    check(new global.ProgressEvent("progress").total === 0 && !new global.ProgressEvent("progress").lengthComputable, "ProgressEvent defaults");
    var rejected = false;
    try { new global.FileList(); } catch (error) { rejected = error instanceof global.TypeError; }
    check(rejected, "FileList is exposed without a public constructor");
  } catch (error) { check(false, "Constructors failed: " + error); }
  return rows;
}
if (typeof document === "undefined") {
  if (typeof ServiceWorkerGlobalScope !== "undefined") {
    onmessage = function(event) { event.ports[0].postMessage(interfaceChecks(self)); };
  } else if (typeof SharedWorkerGlobalScope !== "undefined") {
    onconnect = function(event) { event.ports[0].postMessage(interfaceChecks(self)); close(); };
  } else {
    onmessage = function() { postMessage(interfaceChecks(self)); close(); };
  }
}
