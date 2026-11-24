/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

function handleRequest(request, response) {
  response.setHeader("Cache-Control", "no-store", false);
  var key = "beacon-referrer-" + request.queryString;
  var state;
  getObjectState(key, function(value) {
    if (value) state = value.wrappedJSObject;
  });
  if (!state) {
    state = {posted: false, referrer: "", reader: null,
             QueryInterface: function() { return this; }};
    state.wrappedJSObject = state;
    setObjectState(key, state);
  }
  function receipt(target) {
    target.setHeader("Content-Type", "application/json", false);
    target.write(JSON.stringify({referrer: state.referrer}));
  }
  if (request.method == "GET") {
    if (state.posted) {
      receipt(response);
      setObjectState(key, null);
    } else {
      state.reader = response;
      response.processAsync();
    }
  } else if (request.method == "POST") {
    state.referrer = request.hasHeader("Referer") ? request.getHeader("Referer") : "";
    state.posted = true;
    if (state.reader) {
      receipt(state.reader);
      state.reader.finish();
      setObjectState(key, null);
    }
  } else {
    response.setStatusLine(request.httpVersion, 405, "Method Not Allowed");
  }
}
