/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

add_task(function*() {
  yield SpecialPowers.pushPrefEnv({set: [["javascript.options.mem.notify", true],
                                        ["javascript.options.mem.gc_incremental", true]]});
  let scope = {Services, Components};
  Services.scriptloader.loadSubScript(
    getRootDirectory(gTestPath) + "file_gc_zone_triggers.js", scope);
  let tab = yield BrowserTestUtils.openNewForegroundTab(gBrowser, "data:text/html,<body>");
  try {
    yield scope.checkGCZoneTriggers(tab.linkedBrowser, ok);
  } finally {
    gBrowser.removeTab(tab);
  }
});
