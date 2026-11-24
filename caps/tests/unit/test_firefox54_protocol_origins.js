/* Any copyright is dedicated to the Public Domain.
 * http://creativecommons.org/publicdomain/zero/1.0/ */

function run_test() {
  const {Services} = Components.utils.import("resource://gre/modules/Services.jsm", {});
  const cases = [
    ["http://example.test/a", "http://example.test/b", true],
    ["http://EXAMPLE.test/a", "http://example.test/a", true],
    ["http://example.test:80/a", "http://example.test/a", true],
    ["https://example.test:443/a", "https://example.test/a", true],
    ["http://example.test:81/a", "http://example.test/a", false],
    ["https://example.test:444/a", "https://example.test/a", false],
    ["http://example.test/a", "https://example.test/a", false],
    ["https://a.example.test/a", "https://b.example.test/a", false],
    ["https://user:password@example.test/a", "https://example.test/a", true],
    ["http://example.test/a#fragment", "http://example.test/a?query", true],
    ["http://[2001:db8::1]/a", "http://[2001:DB8::1]/b", true],
    ["http://192.0.2.1/a", "http://192.0.2.2/a", false]
  ];
  for (const [a, b, expected] of cases) {
    const left = Services.scriptSecurityManager.createCodebasePrincipal(Services.io.newURI(a), {});
    const right = Services.scriptSecurityManager.createCodebasePrincipal(Services.io.newURI(b), {});
    do_check_eq(left.origin === right.origin, expected);
    do_check_eq(left.equals(right), expected);
    do_check_eq(left.subsumes(right), expected);
    do_check_eq(right.subsumes(left), expected);
  }
  for (const scheme of ["http", "https", "file", "jar", "resource"]) {
    do_check_eq(Services.io.getProtocolFlags(scheme) & Components.interfaces.nsIProtocolHandler.ORIGIN_IS_FULL_SPEC, 0);
  }
}
