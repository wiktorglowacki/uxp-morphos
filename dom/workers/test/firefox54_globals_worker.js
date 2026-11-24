function checks() {
  var rows = [];
  function check(value, message) { rows.push({pass: !!value, message: message}); }
  check(Object.prototype.hasOwnProperty.call(self, "close"), "close is an own method of the concrete worker global");
  check(!Object.prototype.hasOwnProperty.call(WorkerGlobalScope.prototype, "close"), "base worker global has no close");
  check(typeof self.close === "function", "concrete worker retains callable close");
  check(self.origin === new URL(location.href).origin, "worker origin matches its real URL origin: " +
        String(self.origin) + " === " + new URL(location.href).origin);
  var origin = self.origin;
  self.origin = "replacement";
  check(self.origin === "replacement", "worker origin is replaceable");
  delete self.origin;
  check(self.origin === origin, "deleting replacement restores worker origin");
  var url = new URL("/path?q=one#fragment", location.href);
  check(url.toJSON() === url.href, "URL.toJSON returns canonical href in workers");
  url.searchParams.set("q", "two words");
  check(JSON.stringify(url) === JSON.stringify(url.href), "URL serialization reflects live searchParams updates");
  var inherited = Object.create({ignored: "no"}); inherited.a = "x y"; inherited.b = 2;
  check(new URLSearchParams(inherited).toString() === "a=x+y&b=2", "record initialization converts own values and ignores inherited keys");
  var rejected = false;
  try { new URLSearchParams([["one"]]); } catch (error) { rejected = error instanceof TypeError; }
  check(rejected, "bad sequence tuples throw actual TypeError");
  var before = performance.now(), event = new Event("check"), after = performance.now();
  check(Number.isFinite(event.timeStamp) && event.timeStamp >= before - 2 && event.timeStamp <= after + 2,
        "worker event timestamp is relative monotonic high resolution time");
  check(event.timeStamp < Date.now() / 1000, "worker event timestamp is not epoch milliseconds");
  check(eval("let value = 17; value") === 17, "standard let works without a latestJSVersion preference");
  var foreign = new Request(location.href, {referrer: "https://other-origin.example/referrer"});
  check(foreign.referrer === "about:client", "foreign worker referrer is replaced by client referrer without throwing");
  check(new Request(location.href, {mode: "navigate"}).mode === "same-origin", "Firefox54 explicit navigate mode converts to same-origin");
  return rows;
}
if (typeof SharedWorkerGlobalScope !== "undefined") {
  onconnect = function(event) { event.ports[0].postMessage(checks()); close(); };
} else {
  onmessage = function() { postMessage(checks()); close(); };
}
