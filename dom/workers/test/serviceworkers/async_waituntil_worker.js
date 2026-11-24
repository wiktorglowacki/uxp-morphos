var keepAlivePromise;
var resolvePromise;
var result = "Failed";

onactivate = function(event) {
  event.waitUntil(clients.claim());
}

onmessage = function(event) {
  if (event.data === "Start") {
    event.waitUntil(Promise.reject());

    keepAlivePromise = new Promise(function(resolve, reject) {
      resolvePromise = resolve;
    });

    result = "Success";
    event.waitUntil(keepAlivePromise);
    event.source.postMessage("Started");
  } else if (event.data === "Synthetic") {
    let synthetic = new ExtendableEvent("test");
    let failures = 0;
    function check() {
      try { synthetic.waitUntil(Promise.resolve()); }
      catch (error) { if (error.name === "InvalidStateError") ++failures; }
    }
    check();
    addEventListener("test", check, { once: true });
    dispatchEvent(synthetic);
    event.source.postMessage(failures === 2 ? "synthetic-rejected" : "synthetic-failed");
  } else if (event.data === "NoExtensionMicrotask") {
    Promise.resolve().then(() => reportWaitUntil(event));
  } else if (event.data === "NoExtensionTask") {
    setTimeout(() => reportWaitUntil(event), 0);
  } else if (event.data === "PendingExtensionTask") {
    let resolve;
    event.waitUntil(new Promise(res => { resolve = res; }));
    setTimeout(() => { reportWaitUntil(event); resolve(); }, 0);
  } else if (event.data === "SettledExtensionMicrotask" ||
             event.data === "SettledExtensionExtraMicrotask") {
    let promise = Promise.resolve();
    event.waitUntil(promise);
    promise.then(() => {
      if (event.data === "SettledExtensionMicrotask") reportWaitUntil(event);
      else Promise.resolve().then(() => reportWaitUntil(event));
    });
  } else if (event.data === "LaterResolvedExtensionMicrotask" ||
             event.data === "LaterResolvedExtensionExtraMicrotask") {
    // Resolve after dispatch, so only this event's pending promise keeps the
    // extension window open. Its reaction may extend it; an extra microtask
    // runs after the pending count reaches zero and must be rejected.
    let resolve;
    let promise = new Promise(res => { resolve = res; });
    event.waitUntil(promise);
    promise.then(() => {
      if (event.data === "LaterResolvedExtensionMicrotask") reportWaitUntil(event);
      else Promise.resolve().then(() => reportWaitUntil(event));
    });
    setTimeout(resolve, 0);
  } else if (event.data === "SettledExtensionTask") {
    event.waitUntil(Promise.resolve());
    setTimeout(() => reportWaitUntil(event), 0);
  } else if (event.data === "Result") {
    event.source.postMessage(result);
    if (resolvePromise !== undefined) {
      resolvePromise();
    }
  }
}

addEventListener('fetch', e => {
  let respondWithPromise = new Promise(function(res, rej) {
    setTimeout(() => {
      res(new Response("ok"));
    }, 0);
  });
  e.respondWith(respondWithPromise);
  // Test that waitUntil can be called in the promise handler of the existing
  // lifetime extension promise.
  respondWithPromise.then(() => {
    e.waitUntil(clients.matchAll().then((cls) => {
      if (cls.length != 1) {
        dump("ERROR: no controlled clients.\n");
      }
      let client = cls[0];
      client.postMessage("Done");
    }));
  });
});

function reportWaitUntil(event) {
  let result = "allowed";
  try { event.waitUntil(Promise.resolve()); }
  catch (error) { result = error.name; }
  event.source.postMessage(result + " phase=" + event.eventPhase +
                           " trusted=" + event.isTrusted);
}
