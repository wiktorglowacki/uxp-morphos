/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

function checkBeaconBodyRouting(check) {
  let crossOrigin = window.beaconTestCrossOrigin || "http://example.com";
  let endpoint = location.pathname.replace(/[^/]*$/, "beacon-body-routing.sjs");
  let bytes = new Uint8Array([9, 4, 5, 8]);
  let cases = [
    {body: new Uint8Array([1, 2, 3]).buffer, bytes: "1,2,3", type: "", options: 0},
    {body: new Uint8Array(bytes.buffer, 1, 2), bytes: "4,5", type: "", options: 0},
    {body: new Blob(["{}"], {type: "application/json"}),
     bytes: "123,125", type: "application/json", options: 1}
  ];
  return cases.reduce(function(previous, test, index) {
    return previous.then(function() {
      let query = "?id=" + Date.now() + "-" + index;
      let receipt = new Promise(function(resolve, reject) {
        let request = new XMLHttpRequest();
        request.open("GET", endpoint + query);
        request.timeout = 5000;
        request.onload = function() {
          try { resolve(JSON.parse(request.responseText)); }
          catch (error) { reject(error); }
        };
        request.onerror = request.ontimeout = function() {
          reject(new Error("Beacon receipt request failed"));
        };
        request.send();
      });
      check(navigator.sendBeacon(crossOrigin + endpoint + query, test.body),
            "Beacon body " + index + " was queued");
      return receipt.then(function(result) {
        check(result.bytes.join(",") == test.bytes, "Beacon body bytes " + index);
        check(result.type == test.type, "Beacon content type " + index);
        check(result.options == test.options, "Beacon preflight count " + index);
      });
    });
  }, Promise.resolve());
}
