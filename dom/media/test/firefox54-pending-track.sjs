/* Any copyright is dedicated to the Public Domain.
 * http://creativecommons.org/publicdomain/zero/1.0/ */
function handleRequest(request, response) {
  var query = {};
  request.queryString.split("&").forEach(function(pair) {
    var parts = pair.split("="); query[parts[0]] = parts[1];
  });
  var key = "firefox54-pending-track-" + query.id;
  response.setHeader("Cache-Control", "no-store", false);
  if (query.action === "open") {
    response.setHeader("Content-Type", "text/vtt", false);
    response.processAsync();
    var holder = {response: response, QueryInterface: function() { return this; }};
    holder.wrappedJSObject = holder;
    setObjectState(key, holder);
    return;
  }
  var pending = null;
  getObjectState(key, function(value) { if (value) pending = value.wrappedJSObject.response; });
  if (query.action === "status") {
    response.write(pending ? "pending" : "none");
    return;
  }
  if (!pending) {
    response.setStatusLine(request.httpVersion, 404, "No pending track");
    return;
  }
  setObjectState(key, null);
  try {
    pending.write(query.action === "fail" ? "INVALID VTT\n" : "WEBVTT\n\n00:00.000 --> 00:01.000\nready\n");
    pending.finish();
  } catch (error) {
    // The removal case may already have cancelled the track channel.
    try { pending.finish(); } catch (ignored) {}
  }
  response.write("released");
}
