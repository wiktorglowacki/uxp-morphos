/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

function handleRequest(request, response) {
  response.setHeader("Cache-Control", "no-store", false);
  var key = "body-routing-" + request.queryString;
  var state;
  getObjectState(key, function(value) {
    if (value) state = value.wrappedJSObject;
  });
  if (!state) {
    state = {options: 0, posted: false, bytes: [], type: "", reader: null,
             QueryInterface: function() { return this; }};
    state.wrappedJSObject = state;
    setObjectState(key, state);
  }
  if (request.hasHeader("Origin")) {
    response.setHeader("Access-Control-Allow-Origin", request.getHeader("Origin"), false);
    response.setHeader("Access-Control-Allow-Credentials", "true", false);
  }
  response.setHeader("Access-Control-Allow-Headers", "content-type", false);
  response.setHeader("Access-Control-Allow-Methods", "POST", false);

  function receipt(target) {
    target.setHeader("Content-Type", "application/json", false);
    target.write(JSON.stringify({options: state.options, bytes: state.bytes, type: state.type}));
  }
  if (request.method == "OPTIONS") {
    ++state.options;
  } else if (request.method == "GET") {
    if (state.posted) {
      receipt(response);
      setObjectState(key, null);
    } else {
      state.reader = response;
      response.processAsync();
    }
  } else if (request.method == "POST") {
    var stream = Components.classes["@mozilla.org/binaryinputstream;1"]
                 .createInstance(Components.interfaces.nsIBinaryInputStream);
    stream.setInputStream(request.bodyInputStream);
    while (stream.available()) {
      Array.prototype.push.apply(state.bytes, stream.readByteArray(stream.available()));
    }
    state.type = request.hasHeader("Content-Type") ? request.getHeader("Content-Type") : "";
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
