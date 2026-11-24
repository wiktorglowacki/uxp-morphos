/* Any copyright is dedicated to the Public Domain.
 * http://creativecommons.org/publicdomain/zero/1.0/ */

function run_test() {
  const Cc = Components.classes, Ci = Components.interfaces;
  const {Services} = Components.utils.import("resource://gre/modules/Services.jsm", {});
  const locales = Cc["@mozilla.org/intl/localeservice;1"].getService(Ci.mozILocaleService);
  const chrome = Cc["@mozilla.org/chrome/chrome-registry;1"].getService(Ci.nsIToolkitChromeRegistry);
  const expected = chrome.getSelectedLocale("global", false) || "en-US";
  const appLocale = locales.getAppLocale();
  const appLocales = locales.getAppLocales();
  do_check_eq(appLocale, expected);
  do_check_true(Array.isArray(appLocales) && appLocales.length > 0);
  do_check_eq(appLocales[0], appLocale);
  do_check_eq(appLocales[appLocales.length - 1], "en-US");
  do_check_eq(appLocales.filter(locale => locale === "en-US").length, 1);
  do_check_true(Services.locale.getApplicationLocale() instanceof Ci.nsILocale);

  const factory = Cc["@mozilla.org/intl/collation-factory;1"].createInstance(Ci.nsICollationFactory);
  const defaultCollation = factory.CreateCollation();
  const explicitCollation = factory.CreateCollationForLocale(appLocale);
  const englishCollation = factory.CreateCollationForLocale("en-US");
  do_check_true(defaultCollation instanceof Ci.nsICollation);
  do_check_true(explicitCollation instanceof Ci.nsICollation);
  do_check_true(englishCollation instanceof Ci.nsICollation);

  function sign(value) { return value < 0 ? -1 : value > 0 ? 1 : 0; }
  for (const strength of [0, 1, 2, 3]) {
    for (const [left, right] of [["alpha", "beta"], ["Alpha", "alpha"], ["x", "x"], ["beta", "alpha"]]) {
      const result = sign(defaultCollation.compareString(strength, left, right));
      do_check_eq(result, sign(explicitCollation.compareString(strength, left, right)));
      do_check_eq(result, -sign(defaultCollation.compareString(strength, right, left)));
    }
    do_check_true(defaultCollation.compareString(strength, "alpha", "beta") < 0);
  }
}
