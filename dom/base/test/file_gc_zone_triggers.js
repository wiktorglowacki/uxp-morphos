/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

function checkGCZoneTriggers(browser, check) {
  let win = browser.ownerDocument.defaultView;
  let doc = browser.contentDocument;
  let utils = win.QueryInterface(Components.interfaces.nsIInterfaceRequestor)
                 .getInterface(Components.interfaces.nsIDOMWindowUtils);

  // Wait for the full collection's asynchronous report before observing the
  // subframe collection, so its report cannot be mistaken for the next one.
  return new Promise(function(resolve, reject) {
    let timer = win.setTimeout(function() {
      Services.obs.removeObserver(observer, "garbage-collection-statistics");
      reject(new Error("No full-GC statistics"));
    }, 5000);
    let observer = {
      observe() {
        win.clearTimeout(timer);
        Services.obs.removeObserver(observer, "garbage-collection-statistics");
        resolve();
      }
    };
    Services.obs.addObserver(observer, "garbage-collection-statistics", false);
    Components.utils.forceGC();
  }).then(function() {
    let frame = doc.createElement("iframe");
    return new Promise(function(resolve, reject) {
      let timer = win.setTimeout(function() {
        cleanup();
        reject(new Error("Subframe load did not complete"));
      }, 5000);
      let attempts = 0;
      let observer = {
        observe(subject, topic, data) {
          cleanup();
          try {
            let stats = JSON.parse(data);
            check(frame.contentDocument.readyState == "complete", "Subframe loaded");
            check(typeof stats.zones_collected == "number", "GC reports its zone count");
            check(stats.zones_collected > 0, "A zone was collected");
            check(stats.zones_collected < stats.total_zones,
                  "Subframe lifecycle collects fewer than all runtime zones");
            resolve();
          } catch (error) {
            reject(error);
          }
        }
      };
      function cleanup() {
        win.clearTimeout(timer);
        Services.obs.removeObserver(observer, "garbage-collection-statistics");
      }
      function pump() {
        if (++attempts > 96) {
          cleanup();
          reject(new Error("No GC statistics after 96 collector timer steps"));
          return;
        }
        utils.runNextCollectorTimer();
        timer = win.setTimeout(pump, 0);
      }
      Services.obs.addObserver(observer, "garbage-collection-statistics", false);
      frame.onload = function() {
        frame.onload = null;
        win.clearTimeout(timer);
        pump();
      };
      frame.src = "data:text/html,<p>zone trigger</p>";
      doc.body.appendChild(frame);
    });
  });
}
