function runClipboardTest() {
  var Cc = Components.classes, Ci = Components.interfaces;
  Components.utils.import("resource://gre/modules/Services.jsm");
  var clipboard = Cc["@mozilla.org/widget/clipboard;1"].getService(Ci.nsIClipboard);
  var checks = 0, started = Date.now(), phase = "ready";
  var browser = "browser line one\nGr\u00fc\u00dfe \u6f22\u5b57 \ud83d\udd34";
  var browserHTML = "<b>Gr\u00fc\u00dfe \ud83d\udd34</b>";
  var external = "external line one\n\u6f22\u5b57 \ud83d\udd34";
  var externalHTML = "<i>external \ud83d\udd34</i>";
  var final = "native clipboard survives logical empty and browser exit \ud83d\udd34";
  function file(path) {
    var f = Cc["@mozilla.org/file/local;1"].createInstance(Ci.nsIFile);
    f.initWithPath(path); return f;
  }
  function write(path, text, append) {
    var stream = Cc["@mozilla.org/network/file-output-stream;1"].createInstance(Ci.nsIFileOutputStream);
    stream.init(file(path), 0x02 | 0x08 | (append ? 0x10 : 0x20), 0o600, 0);
    try { stream.write(text, text.length); } finally { stream.close(); }
  }
  function readState() {
    var f = file("XFER:clipboard-native-state");
    if (!f.exists()) return "";
    var input = Cc["@mozilla.org/network/file-input-stream;1"].createInstance(Ci.nsIFileInputStream);
    input.init(f, 0x01, 0, 0);
    var stream = Cc["@mozilla.org/scriptableinputstream;1"].createInstance(Ci.nsIScriptableInputStream);
    stream.init(input);
    try { return stream.read(stream.available()); } finally { stream.close(); }
  }
  function log(kind, detail) {
    var row = {kind:kind, phase:phase, checks:checks, elapsedMS:Date.now()-started, detail:detail};
    var line = "MORPHOS-CLIPBOARD " + JSON.stringify(row) + "\n";
    dump(line); write("XFER:clipboard-browser-results.jsonl", JSON.stringify(row) + "\n", true);
    document.getElementById("result").setAttribute("value", line);
  }
  function check(value, label) {
    ++checks;
    if (!value) throw new Error(label);
    log("check-PASS", label);
  }
  function transferable(flavors) {
    var t = Cc["@mozilla.org/widget/transferable;1"].createInstance(Ci.nsITransferable);
    t.init(null); flavors.forEach(function(name) { t.addDataFlavor(name); }); return t;
  }
  function put(t, name, text) {
    var s = Cc["@mozilla.org/supports-string;1"].createInstance(Ci.nsISupportsString);
    s.data = text; t.setTransferData(name, s, text.length * 2);
  }
  function get(name) {
    var t = transferable([name]), data = {}, length = {};
    clipboard.getData(t, Ci.nsIClipboard.kGlobalClipboard);
    t.getTransferData(name, data, length);
    var text = data.value.QueryInterface(Ci.nsISupportsString).data;
    check(length.value === text.length * 2, name + " UTF-16 byte count");
    return text;
  }
  function fails(operation) { try { operation(); return false; } catch (error) { return true; } }
  function has(name) { return clipboard.hasDataMatchingFlavors([name], 1, Ci.nsIClipboard.kGlobalClipboard); }
  function state(value) { write("XFER:clipboard-browser-state", value, false); }
  function finish(error) {
    phase = "finished";
    if (error) { log("FAIL", {message:String(error), stack:error.stack || ""}); state("FAIL"); }
    else { log("PASS", {checks:checks}); state("done"); }
    document.title = "MORPHOS-CLIPBOARD:" + (error ? "FAIL" : "PASS");
    window.setTimeout(function() { Services.startup.quit(Ci.nsIAppStartup.eAttemptQuit); }, 1500);
  }
  var source;
  function tick() {
    try {
      if (Date.now() - started > 180000) throw new Error("native peer/clipboard phase timeout");
      var peer = readState();
      if (peer === "FAIL") throw new Error("independent native peer failed");
      if (phase === "ready" && peer === "ready") {
        check(!clipboard.supportsSelectionClipboard() && !clipboard.supportsFindClipboard(), "only global clipboard supported");
        source = transferable(["text/unicode", "text/html", "application/x-morphos-private"]);
        put(source, "text/unicode", browser); put(source, "text/html", browserHTML);
        put(source, "application/x-morphos-private", "never cache this private value");
        clipboard.setData(source, null, Ci.nsIClipboard.kGlobalClipboard);
        check(get("text/unicode") === browser, "browser Unicode multiline/astral roundtrip");
        check(get("text/html") === browserHTML, "browser HTML roundtrip");
        check(has("text/unicode") && has("text/html"), "public native flavors available");
        check(!has("application/x-morphos-private"), "private flavor not advertised");
        check(fails(function() { get("application/x-morphos-private"); }), "private data never returned from old cache");
        phase = "external"; state("browser-ready");
      } else if (phase === "external" && peer === "external") {
        check(get("text/unicode") === external, "independent app replaced browser plain text");
        check(get("text/html") === externalHTML, "independent app replaced browser HTML");
        check(!has("application/x-morphos-private"), "external overwrite cannot revive private data");
        clipboard.setData(source, null, Ci.nsIClipboard.kGlobalClipboard);
        check(get("text/unicode") === browser, "same transferable republishes after external overwrite");
        phase = "empty"; state("external-read");
      } else if (phase === "empty" && peer === "empty") {
        check(!has("text/unicode") && !has("text/html"), "actual empty native FTXT advertises no text");
        check(fails(function() { get("text/unicode"); }), "actual empty native clip fails without stale data");
        phase = "final"; state("empty-read");
      } else if (phase === "final" && peer === "final") {
        check(get("text/unicode") === final, "fresh external plain text after empty clip");
        check(!has("text/html"), "new plain clip removes previous HTML");
        clipboard.emptyClipboard(Ci.nsIClipboard.kGlobalClipboard);
        check(get("text/unicode") === final, "logical empty preserves native text");
        var empty = transferable(["text/unicode"]); put(empty, "text/unicode", "");
        check(fails(function() { clipboard.setData(empty, null, Ci.nsIClipboard.kGlobalClipboard); }), "empty copy reports failure");
        check(get("text/unicode") === final, "failed empty copy preserves native text");
        var binary = transferable(["text/unicode"]); put(binary, "text/unicode", "a\0b");
        check(fails(function() { clipboard.setData(binary, null, Ci.nsIClipboard.kGlobalClipboard); }), "embedded NUL copy reports failure");
        check(get("text/unicode") === final, "failed binary copy preserves native text");
        finish(null); return;
      }
      window.setTimeout(tick, 200);
    } catch (error) { finish(error); }
  }
  write("XFER:clipboard-browser-results.jsonl", "", false);
  tick();
}
