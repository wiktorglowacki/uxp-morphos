/* Any copyright is dedicated to the Public Domain.
 * http://creativecommons.org/publicdomain/zero/1.0/ */

#include "gtest/gtest.h"
#include "mozilla/Preferences.h"
#include "mozilla/net/HttpAuthUtils.h"
#include "nsIURI.h"
#include "nsNetUtil.h"

using mozilla::Preferences;
using mozilla::net::auth::URIMatchesPrefPattern;

TEST(HttpAuthUtils, TrustedOriginPatterns)
{
  const char* pref = "network.auth.firefox54-test-patterns";
  struct AutoClearPref {
    const char* name;
    ~AutoClearPref() { Preferences::ClearUser(name); }
  } cleanup{pref};
  Preferences::ClearUser(pref);

  struct Case { const char* uri; const char* pattern; bool match; };
  const Case cases[] = {
    {"https://example.test/", "", false},
    {"https://example.test/", "example.test", true},
    {"https://example.test/", "sub.example.test", false},
    {"https://example.test/", ".example.test", false},
    {"https://example.test/", "evilexample.test", false},
    {"https://example.test/", "https://", true},
    {"https://example.test/", "http://", false},
    {"https://example.test/", "https://example.test", true},
    {"https://example.test/", "http://example.test", false},
    {"https://example.test/", "example.test:443", true},
    {"https://example.test/", "example.test:80", false},
    {"https://example.test/", "example.test:", false},
    {"https://example.test/", "example.test:-1", false},
    {"https://example.test/", "example.test:65536", false},
    {"https://example.test/", "example.test:443x", false},
    {"https://example.test/", "example.test/path", false},
    {"https://example.test/", "unrelated.test, example.test", true},
    {"https://example.test/", "unrelated.test,, example.test", true},
    {"https://example.test/", ", example.test", true},
    {"https://example.test/", " , , ", false},
    {"https://example.test/", "example.test ", false},
    {"https://example.test/", "https://:443", true},
    {"https://example.test/", "https://:80", false},
    {"https://example.test/", "*", false},
    {"https://example.test/", "EXAMPLE.TEST", true},
    {"https://example.test/", "HTTPS://example.test", false},
    {"https://example.test/", "unrelated.test", false},
    {"https://sub.example.test/", "example.test", true},
    {"https://sub.example.test/", ".example.test", true},
    {"https://sub.example.test/", "https://example.test", true},
    {"https://sub.example.test/", "otherexample.test", false},
    {"https://sub.example.test/", "example.test:443", true},
    {"https://evilexample.test/", "example.test", false},
    {"https://example.test.evil/", "example.test", false},
    {"https://example.test:8443/", "example.test:8443", true},
    {"https://example.test:8443/", "example.test:443", false},
    {"https://example.test:8443/", "example.test", true},
    {"http://example.test/", "example.test:80", true},
    {"http://example.test/", "https://example.test", false},
    {"https://[::1]/", "[::1]", true},
    {"https://[::1]/", "[::1]:443", true},
    {"https://[::1]/", "[::2]", false},
    {"https://[::1]/", "[::1]:80", false},
    {"https://[::1]/", "[::1]broken", false},
    {"https://[::1]/", "::1", false},
    {"https://[::1]/", "[::1", false},
    {"https://[::1]/", "https://[::1]", false},
    {"https://localhost/", "localhost", true},
    {"about:blank", "https://", false},
  };
  for (const Case& item : cases) {
    nsCOMPtr<nsIURI> uri;
    ASSERT_EQ(NS_OK, NS_NewURI(getter_AddRefs(uri), item.uri));
    ASSERT_EQ(NS_OK, Preferences::SetCString(pref, item.pattern));
    EXPECT_EQ(item.match, URIMatchesPrefPattern(uri, pref))
      << item.uri << " against " << item.pattern;
  }

  nsCOMPtr<nsIURI> uri;
  ASSERT_EQ(NS_OK, NS_NewURI(getter_AddRefs(uri), "https://example.test/"));
  Preferences::ClearUser(pref);
  EXPECT_FALSE(URIMatchesPrefPattern(uri, pref));
}
