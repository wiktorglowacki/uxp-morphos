async function xhrUnicodeChecks() {
  var rows = [];
  function check(pass, message) { rows.push({pass: !!pass, message: message}); }
  function request(method, url, body) {
    return new Promise(function(resolve, reject) {
      var xhr = new XMLHttpRequest();
      xhr.open(method, url, true);
      xhr.timeout = 10000;
      xhr.onload = function() { resolve(xhr); };
      xhr.onerror = xhr.ontimeout = function() { reject(Error("XHR failed for " + method)); };
      xhr.send(body);
    });
  }
  var inputs = ["plain", "A\uD800B", "A\uDC00B", "A\uD83D\uDE00B"];
  var scalar = ["plain", "A\uFFFDB", "A\uFFFDB", "A\uD83D\uDE00B"];
  for (var i = 0; i < inputs.length; i++) {
    var xhr = await request("GET", "echo.sjs?q=" + inputs[i], null);
    var expectedQuery = "q=" + encodeURI(scalar[i]);
    check(xhr.status === 200, "GET " + i + " succeeds");
    check(xhr.responseText === expectedQuery, "GET " + i + " normalizes URL scalar values");
    check(xhr.responseURL === new URL("echo.sjs?" + expectedQuery, location.href).href,
          "GET " + i + " returns the canonical responseURL");
  }
  for (var i = 0; i < inputs.length; i++) {
    var xhr = await request("POST", "echo.sjs", inputs[i]);
    check(xhr.status === 200, "POST " + i + " succeeds");
    check(xhr.responseText === scalar[i], "POST " + i + " normalizes body scalar values");
  }
  var calls = 0;
  var xhr = await request("POST", "echo.sjs", {toString: function() { calls++; return "A\uD800B"; }});
  check(calls === 1, "String-body conversion calls toString once");
  check(xhr.responseText === "A\uFFFDB", "Converted body normalizes unpaired surrogates");
  xhr = await request("POST", "echo.sjs", null);
  check(xhr.responseText === "", "Nullable body still sends no data");
  xhr = new XMLHttpRequest();
  xhr.open("GET", "echo.sjs", true, "user\uD800", "pass\uDC00");
  check(xhr.readyState === XMLHttpRequest.OPENED, "Unpaired-surrogate credentials normalize without rejecting open");
  xhr.abort();
  return rows;
}
if (typeof document === "undefined") {
  onmessage = async function() {
    try { postMessage(await xhrUnicodeChecks()); }
    catch (error) { postMessage([{pass: false, message: String(error)}]); }
    close();
  };
}
