/* Any copyright is dedicated to the Public Domain.
 * http://creativecommons.org/publicdomain/zero/1.0/ */

function run_test() {
  const Ci = Components.interfaces;
  const Cc = Components.classes;
  const ssm = Cc["@mozilla.org/scriptsecuritymanager;1"]
                .getService(Ci.nsIScriptSecurityManager);
  const serializer = Cc["@mozilla.org/network/serialization-helper;1"]
                       .getService(Ci.nsISerializationHelper);
  for (let attrs of [{}, {userContextId: 7}, {privateBrowsingId: 1}]) {
    let principal = ssm.createNullPrincipal(attrs);
    let restored = serializer.deserializeObject(serializer.serializeToString(principal))
                             .QueryInterface(Ci.nsIPrincipal);
    do_check_true(restored.isNullPrincipal);
    do_check_eq(restored.URI.spec, principal.URI.spec);
    do_check_eq(restored.origin, principal.origin);
    do_check_eq(restored.originAttributes.userContextId,
                principal.originAttributes.userContextId);
    do_check_eq(restored.originAttributes.privateBrowsingId,
                principal.originAttributes.privateBrowsingId);
    // URI persistence does not change this fork's pointer-only subsumption.
    do_check_false(principal.equals(restored));
    do_check_false(restored.equals(principal));
    let again = serializer.deserializeObject(serializer.serializeToString(restored))
                          .QueryInterface(Ci.nsIPrincipal);
    do_check_eq(again.origin, principal.origin);
    do_check_eq(again.URI.spec, principal.URI.spec);
  }
}
