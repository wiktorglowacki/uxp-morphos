/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

add_task(function*() {
  let tab = gBrowser.addTab();
  try {
    let uri = "data:video/webm,";
    let loaded = BrowserTestUtils.browserLoaded(tab.linkedBrowser, false, uri);
    tab.linkedBrowser.loadURI(uri);
    yield loaded;
    yield ContentTask.spawn(tab.linkedBrowser, null, function() {
      let doc = content.document;
      is(doc.contentType, "video/webm", "Loaded a top-level media document");
      is(doc.body.firstElementChild.localName, "video", "Media element was created");
      let script = doc.querySelector("script[src='chrome://global/content/TopLevelVideoDocument.js']");
      ok(script, "Top-level video controls script was linked");
      is(script.type, "text/javascript", "Controls script uses the default JavaScript language");
      is(script.src, "chrome://global/content/TopLevelVideoDocument.js", "Controls script source is unchanged");
    });
  } finally {
    gBrowser.removeTab(tab);
  }
});
