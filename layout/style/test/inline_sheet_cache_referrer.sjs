// Actual CSS-image request referrer; shared by Mochitest and the native adapter.
function handleRequest(request, response) {
  var query = {};
  request.queryString.split("&").forEach(function(part) {
    var pair = part.split("="); query[pair[0]] = decodeURIComponent(pair[1] || "");
  });
  if (!/^[0-9]+-[0-9]+$/.test(query.id || "")) {
    response.setStatusLine(request.httpVersion, 400, "Bad request"); return;
  }
  response.setHeader("Cache-Control", "no-store", false);
  var key = "r69-inline-cache-" + query.id;
  if (query.mode === "image") {
    setState(key, JSON.stringify({seen: true,
      referer: request.hasHeader("Referer") ? request.getHeader("Referer") : null}));
    response.setHeader("Content-Type", "image/gif", false);
    response.write("GIF89a\x01\x00\x01\x00\x80\x00\x00\x00\x00\x00\xff\xff\xff!\xf9\x04\x01\x00\x00\x00\x00,\x00\x00\x00\x00\x01\x00\x01\x00\x00\x02\x02D\x01\x00;");
  } else if (query.mode === "result") {
    response.setHeader("Content-Type", "application/json", false);
    response.write(getState(key) || JSON.stringify({seen: false, referer: null}));
  } else {
    response.setStatusLine(request.httpVersion, 400, "Bad request");
  }
}
