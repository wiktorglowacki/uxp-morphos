Cu.import("resource://gre/modules/NetUtil.jsm");
Cu.import("resource://gre/modules/Services.jsm");

function test_policy(test) {
  do_print("Running test: " + test.toSource());

  var uri = NetUtil.newURI(test.url, "", null)
  var referrer = NetUtil.newURI(test.referrer, "", null);
  var chan = NetUtil.newChannel({
    uri: uri,
    loadingPrincipal: Services.scriptSecurityManager.getSystemPrincipal(),
    triggeringPrincipal: Services.scriptSecurityManager.createCodebasePrincipal(referrer, {}),
    contentPolicyType: Ci.nsIContentPolicy.TYPE_OTHER
  });

  chan.QueryInterface(Components.interfaces.nsIHttpChannel);
  if (test.useProperty) {
    chan.referrer = referrer;
  } else {
    chan.setReferrerWithPolicy(referrer, test.policy);
  }
  if (test.expectedPolicy !== undefined) {
    do_check_eq(chan.referrerPolicy, test.expectedPolicy);
  }
  if (test.expectedReferrerSpec === undefined) {
    var missingHeader = false;
    try {
      chan.getRequestHeader("Referer");
    } catch(e) {
      do_check_eq(e.result, Cr.NS_ERROR_NOT_AVAILABLE);
      missingHeader = true;
    }
    do_check_true(missingHeader);
    do_check_eq(chan.referrer, null);
  } else {
    var header = chan.getRequestHeader("Referer");
    do_check_eq(header, test.expectedReferrerSpec);
    do_check_eq(chan.referrer.asciiSpec, test.expectedReferrerSpec);
  }
}

const nsIHttpChannel = Ci.nsIHttpChannel;
var gTests = [
  {
    policy: nsIHttpChannel.REFERRER_POLICY_UNSET,
    url: "https://test.example/foo",
    referrer: "https://test.example/referrer",
    expectedReferrerSpec: "https://test.example/referrer"
  },
  {
    policy: nsIHttpChannel.REFERRER_POLICY_UNSET,
    url: "https://sub1.\xe4lt.example/foo",
    referrer: "https://sub1.\xe4lt.example/referrer",
    expectedReferrerSpec: "https://sub1.xn--lt-uia.example/referrer"
  },
  {
    policy: nsIHttpChannel.REFERRER_POLICY_UNSET,
    url: "http://test.example/foo",
    referrer: "https://test.example/referrer",
    expectedReferrerSpec: undefined
  },
  {
    policy: nsIHttpChannel.REFERRER_POLICY_NO_REFERRER,
    url: "https://test.example/foo",
    referrer: "https://test.example/referrer",
    expectedReferrerSpec: undefined
  },
  {
    policy: nsIHttpChannel.REFERRER_POLICY_ORIGIN,
    url: "https://test.example/foo",
    referrer: "https://test.example/referrer",
    expectedReferrerSpec: "https://test.example/"
  },
  {
    policy: nsIHttpChannel.REFERRER_POLICY_ORIGIN,
    url: "https://sub1.\xe4lt.example/foo",
    referrer: "https://sub1.\xe4lt.example/referrer",
    expectedReferrerSpec: "https://sub1.xn--lt-uia.example/"
  },
  {
    policy: nsIHttpChannel.REFERRER_POLICY_UNSAFE_URL,
    url: "https://test.example/foo",
    referrer: "https://test.example/referrer",
    expectedReferrerSpec: "https://test.example/referrer"
  },
  {
    policy: nsIHttpChannel.REFERRER_POLICY_UNSAFE_URL,
    url: "https://sub1.\xe4lt.example/foo",
    referrer: "https://sub1.\xe4lt.example/referrer",
    expectedReferrerSpec: "https://sub1.xn--lt-uia.example/referrer"
  },
  {
    policy: nsIHttpChannel.REFERRER_POLICY_UNSAFE_URL,
    url: "http://test.example/foo",
    referrer: "https://test.example/referrer",
    expectedReferrerSpec: "https://test.example/referrer"
  },
  {
    policy: nsIHttpChannel.REFERRER_POLICY_UNSAFE_URL,
    url: "http://sub1.\xe4lt.example/foo",
    referrer: "https://sub1.\xe4lt.example/referrer",
    expectedReferrerSpec: "https://sub1.xn--lt-uia.example/referrer"
  },
];

function run_test() {
  Services.prefs.setIntPref("network.http.referer.userControlPolicy", 3);
  do_register_cleanup(() => Services.prefs.clearUserPref("network.http.referer.userControlPolicy"));
  gTests.forEach(test => test_policy(test));

  // Both the property setter and UNSET must resolve the current preference.
  // Explicit policies, including the legacy DEFAULT alias, must override it.
  for (let useProperty of [false, true]) {
    for (let pref of [0, 1, 2, 3, 99]) {
      Services.prefs.setIntPref("network.http.referer.userControlPolicy", pref);
      let policy = [nsIHttpChannel.REFERRER_POLICY_NO_REFERRER,
                    nsIHttpChannel.REFERRER_POLICY_SAME_ORIGIN,
                    nsIHttpChannel.REFERRER_POLICY_STRICT_ORIGIN_WHEN_XORIGIN][pref];
      if (policy === undefined) {
        policy = nsIHttpChannel.REFERRER_POLICY_NO_REFERRER_WHEN_DOWNGRADE;
      }
      for (let sameOrigin of [false, true]) {
        let referrer = "https://test.example/referrer";
        test_policy({
          policy: nsIHttpChannel.REFERRER_POLICY_UNSET,
          useProperty,
          expectedPolicy: policy,
          url: sameOrigin ? "https://test.example/foo" : "https://other.example/foo",
          referrer,
          expectedReferrerSpec: pref === 0 || (pref === 1 && !sameOrigin) ? undefined :
            pref === 2 && !sameOrigin ? "https://test.example/" : referrer
        });
      }
    }
  }
  Services.prefs.setIntPref("network.http.referer.userControlPolicy", 0);
  for (let policy of [nsIHttpChannel.REFERRER_POLICY_DEFAULT,
                      nsIHttpChannel.REFERRER_POLICY_ORIGIN,
                      nsIHttpChannel.REFERRER_POLICY_UNSAFE_URL]) {
    test_policy({
      policy,
      expectedPolicy: policy,
      url: "https://other.example/foo",
      referrer: "https://test.example/referrer",
      expectedReferrerSpec: policy === nsIHttpChannel.REFERRER_POLICY_ORIGIN ?
        "https://test.example/" : "https://test.example/referrer"
    });
  }
  Services.prefs.setIntPref("network.http.referer.userControlPolicy", 2);
  test_policy({
    policy: nsIHttpChannel.REFERRER_POLICY_UNSET,
    expectedPolicy: nsIHttpChannel.REFERRER_POLICY_STRICT_ORIGIN_WHEN_XORIGIN,
    url: "http://other.example/foo",
    referrer: "https://test.example/referrer"
  });
}
