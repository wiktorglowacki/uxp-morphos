/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

function checkHeadersNormalization(HeadersCtor, check) {
  function value(headers, expected, message) {
    check(headers.get("x-test") === expected, message + " through get");
    check(Array.from(headers.values())[0] === expected,
          message + " through iteration");
  }
  function rejects(operation, message) {
    let rejected = false;
    try { operation(); } catch (error) { rejected = error.name === "TypeError"; }
    check(rejected, message);
  }

  let headers = new HeadersCtor();
  headers.append("X-Test", " \tvalue\t ");
  value(headers, "value", "Append stores normalized whitespace");
  headers.set("X-Test", "\r\n replacement \r\n");
  value(headers, "replacement", "Set replaces the cached value with normalized bytes");
  headers.delete("X-Test");
  headers.set("X-Test", "\t fresh \t");
  value(headers, "fresh", "Set inserts normalized bytes after deletion");
  headers.set("X-Test", "\t\r\n ");
  value(headers, "", "Whitespace-only value remains an empty header");
  check(headers.has("x-test"), "Empty normalized value does not delete its header");

  value(new HeadersCtor([["X-Test", " \tsequence "]]), "sequence",
        "Sequence constructor uses shared normalization");
  value(new HeadersCtor({"X-Test": " \trecord\t "}), "record",
        "Record constructor uses shared normalization");
  headers.set("X-Test", " \tcopy\t ");
  value(new HeadersCtor(headers), "copy", "Headers copy preserves normalized bytes");

  headers.set("X-Test", "internal \t whitespace");
  value(headers, "internal \t whitespace", "Internal whitespace is preserved");
  rejects(function() { headers.append("X-Test", "bad\r\nline"); },
          "Append rejects embedded line breaks");
  rejects(function() { headers.set("X-Test", "bad\nline"); },
          "Set rejects embedded line breaks");
  rejects(function() { headers.append("X-Test", "bad\0value"); },
          "Append rejects null bytes");
  value(headers, "internal \t whitespace", "Rejected values leave stored bytes unchanged");
}
