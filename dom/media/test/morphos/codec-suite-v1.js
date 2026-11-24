/* Disposable privileged fixture. Never install this in a release package. */
function runCodecSuite() {
  "use strict";
  var Cc = Components.classes, Ci = Components.interfaces, Cu = Components.utils;
  var scope = {};
  Cu.import("resource://gre/modules/Services.jsm", scope);
  var Services = scope.Services;
  if (!Services.scriptSecurityManager.isSystemPrincipal(document.nodePrincipal))
    throw new Error("Codec fixture requires a registered chrome package");
  var query = document.location.search;
  function argument(name, fallback) {
    var match = new RegExp("[?&]" + name + "=([^&]*)").exec(query);
    return match ? decodeURIComponent(match[1]) : fallback;
  }
  var expected = argument("expect", "baseline");
  if (expected !== "baseline" && expected !== "enabled")
    throw new Error("expect must be baseline or enabled");
  var base = argument("base", "file:///XFER:codec-fixtures-v1/");
  if (base.slice(-1) !== "/") throw new Error("base must end with /");
  var video = document.getElementById("video"), started = Date.now();
  var row = 0, checks = 0, finished = false, urls = [];
  var output = Cc["@mozilla.org/file/local;1"].createInstance(Ci.nsIFile);
  // XFER: is the writable disk the fixture itself is staged on; never RAM:.
  output.initWithPath("XFER:codec-suite-v1.jsonl");
  var stream = Cc["@mozilla.org/network/file-output-stream;1"]
    .createInstance(Ci.nsIFileOutputStream);
  stream.init(output, 0x02 | 0x08 | 0x20, 0o600, 0);
  stream.close();
  function log(kind, detail) {
    if (++row > 100) throw new Error("Unexpected codec fixture record count");
    var line = JSON.stringify({prefix:"MORPHOS-CODEC1", row:row,
      wall:(Date.now() - started) / 1000, kind:kind, detail:detail}) + "\n";
    line = line.replace(/[^\x00-\x7f]/g, function(c) {
      return "\\u" + ("0000" + c.charCodeAt(0).toString(16)).slice(-4);
    });
    dump("MORPHOS-CODEC1 " + line);
    stream.init(output, 0x02 | 0x08 | 0x10, 0o600, 0);
    stream.write(line, line.length);
    stream.close();
  }
  function check(value, message) {
    ++checks;
    if (!value) throw new Error(message);
  }
  function snapshot() {
    var buffered = [];
    for (var i = 0; i < video.buffered.length; ++i)
      buffered.push([video.buffered.start(i), video.buffered.end(i)]);
    return {time:video.currentTime, duration:video.duration,
      paused:video.paused, ended:video.ended, ready:video.readyState,
      decoded:video.mozDecodedFrames, presented:video.mozPresentedFrames,
      hasAudio:video.mozHasAudio, width:video.videoWidth, height:video.videoHeight,
      buffered:buffered, error:video.error ? video.error.code : null};
  }
  function waitFor(name, predicate, timeout, allowMediaError) {
    var since = Date.now();
    return new Promise(function(resolve, reject) {
      function poll() {
        try {
          if (predicate()) { resolve(); return; }
          if (video.error && !allowMediaError)
            throw new Error(name + " media error " + video.error.code);
          if (Date.now() - since > timeout) throw new Error(name + " timeout");
          window.setTimeout(poll, 50);
        } catch (e) { reject(e); }
      }
      poll();
    });
  }
  function reset() {
    video.pause();
    video.removeAttribute("src");
    video.load();
  }
  function playFile(name, needsVideo, needsAudio, shouldDecode) {
    reset();
    video.src = base + name;
    video.muted = false;
    video.volume = 1;
    video.load();
    return waitFor(name + " metadata", function() {
      return video.readyState >= 1 || !!video.error;
    }, 60000, true).then(function() {
      if (!shouldDecode) {
        check(video.error && video.error.code === 4,
              name + " baseline must reject unsupported codec with error 4");
        log("EXPECTED_UNSUPPORTED", {file:name, state:snapshot()});
        return;
      }
      check(!video.error, name + " unexpectedly rejected");
      check(isFinite(video.duration) && video.duration > 0, name + " finite duration");
      if (needsVideo)
        check(video.videoWidth > 0 && video.videoHeight > 0, name + " video metadata");
      if (needsAudio) check(video.mozHasAudio, name + " audio track selected");
      return Promise.resolve(video.play()).then(function() {
        return waitFor(name + " EOS", function() { return video.ended; }, 90000);
      }).then(function() {
        check(video.currentTime >= video.duration - 0.1, name + " premature EOS");
        if (needsVideo)
          check(video.mozDecodedFrames > 1 && video.mozPresentedFrames > 1,
                name + " actual decoded and presented frames");
        check(!video.error, name + " error after playback");
        log("PLAYBACK_PASS", {file:name, state:snapshot()});
      });
    });
  }
  function once(target, name) {
    return new Promise(function(resolve) {
      function done(event) {
        target.removeEventListener(name, done);
        resolve(event);
      }
      target.addEventListener(name, done);
    });
  }
  function append(sb, bytes) {
    var complete = once(sb, "updateend");
    sb.appendBuffer(bytes);
    return complete.then(function() { check(!sb.updating, "append completed"); });
  }
  function mseRecovery() {
    reset();
    var ms = new MediaSource(), sb, bytes;
    var url = URL.createObjectURL(ms);
    urls.push(url);
    var opened = once(ms, "sourceopen");
    video.src = url;
    return opened.then(function() {
      sb = ms.addSourceBuffer('video/webm; codecs="vp8"');
      return new Promise(function(resolve, reject) {
        var xhr = new XMLHttpRequest();
        xhr.open("GET", base + "seek.webm");
        xhr.responseType = "arraybuffer";
        xhr.onload = function() {
          if ((xhr.status !== 0 && xhr.status !== 200) || !xhr.response)
            reject(new Error("MSE fixture load failed"));
          else resolve(xhr.response);
        };
        xhr.onerror = function() { reject(new Error("MSE fixture load error")); };
        xhr.send();
      });
    }).then(function(buffer) {
      bytes = new Uint8Array(buffer);
      // Existing test_WaitingOnMissingData.html boundaries for seek.webm.
      check(bytes.length === 215529, "Exact seek.webm fixture required");
      return append(sb, bytes.subarray(0, 318));
    }).then(function() { return append(sb, bytes.subarray(318, 46712));
    }).then(function() { return append(sb, bytes.subarray(67833));
    }).then(function() {
      var playing = once(video, "playing");
      video.play();
      return playing;
    }).then(function() {
      return waitFor("MSE missing segment", function() {
        return !video.paused && video.readyState < 3 &&
          video.currentTime >= sb.buffered.end(0) - 0.06;
      }, 60000);
    }).then(function() {
      check(ms.readyState === "open" && !sb.updating, "MSE waits for input");
      check(!video.error && video.mozDecodedFrames > 1, "MSE decoded before waiting");
      log("MSE_EXPECTED_STARVATION", snapshot());
      return append(sb, bytes.subarray(46712, 67833));
    }).then(function() {
      ms.endOfStream();
      return waitFor("MSE resumed EOS", function() { return video.ended; }, 60000);
    }).then(function() {
      check(video.currentTime >= 3.9 && !video.error, "MSE recovery reaches EOS");
      log("MSE_RECOVERY_PASS", snapshot());
    });
  }
  function finish(passed, error) {
    if (finished) return;
    finished = true;
    reset();
    urls.forEach(function(url) { URL.revokeObjectURL(url); });
    document.title = "MORPHOS-CODEC1:" + (passed ? "PASS" : "FAIL");
    document.getElementById("result").setAttribute("value", document.title);
    log(passed ? "PASS" : "FAIL", {checks:checks, expect:expected,
      message:error ? String(error) : null});
    if (argument("quit", "0") === "1") window.setTimeout(function() {
      Services.startup.quit(Ci.nsIAppStartup.eAttemptQuit);
    }, 700);
  }
  var types = ['video/mp4; codecs="avc1.4d401e,mp4a.40.2"',
    'audio/mp4; codecs="mp4a.40.2"', 'video/webm; codecs="vp9,opus"',
    'video/webm; codecs="vp8"'];
  log("START", {revision:1, expect:expected, fixture:document.documentURI,
    buildID:Services.appinfo.appBuildID, capabilities:types.map(function(type) {
      return {type:type, canPlayType:video.canPlayType(type),
        mse:MediaSource.isTypeSupported(type)};
    })});
  var enabled = expected === "enabled";
  // The global timeout also covers events that never arrive after setup.
  var deadline = window.setTimeout(function() {
    finish(false, new Error("Codec suite global timeout"));
  }, 300000);
  playFile("bipbop.mp4", true, true, enabled)
    .then(function() { return playFile("small-shot.m4a", false, true, enabled); })
    .then(function() { return playFile("gizmo.webm", true, true, true); })
    .then(mseRecovery)
    .then(function() { window.clearTimeout(deadline); finish(true); })
    .catch(function(error) { window.clearTimeout(deadline); finish(false, error); });
}
