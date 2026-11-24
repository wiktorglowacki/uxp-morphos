/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "gtest/gtest.h"
#include "mozilla/ConsoleReportCollector.h"
#include "nsContentUtils.h"
#include "nsIConsoleService.h"
#include "nsIConsoleMessage.h"
#include "nsIScriptError.h"
#include "nsServiceManagerUtils.h"
#include "nsNetUtil.h"
#include <stdlib.h>

using namespace mozilla;

namespace {

uint32_t CountReports(nsIConsoleService* aConsole, uint64_t aWindowID)
{
  nsIConsoleMessage** messages = nullptr;
  uint32_t count = 0;
  nsresult rv = aConsole->GetMessageArray(&count, &messages);
  EXPECT_EQ(NS_OK, rv);
  if (NS_FAILED(rv)) {
    return 0;
  }
  uint32_t matches = 0;
  for (uint32_t i = 0; i < count; ++i) {
    nsCOMPtr<nsIScriptError> error = do_QueryInterface(messages[i]);
    if (error) {
      nsXPIDLCString category;
      error->GetCategory(getter_Copies(category));
      if (category.EqualsLiteral("bluefox54-console-gtest")) {
        uint64_t windowID = 0;
        error->GetInnerWindowID(&windowID);
        if (windowID == aWindowID) {
          nsAutoString source;
          error->GetSourceName(source);
          EXPECT_TRUE(source.EqualsLiteral("http://example.invalid/console54.js"));
          uint32_t line = 0;
          error->GetLineNumber(&line);
          EXPECT_EQ(17u, line);
          ++matches;
        }
      }
    }
    NS_RELEASE(messages[i]);
  }
  free(messages);
  return matches;
}

}

TEST(ConsoleReportCollector, WindowIDSaveAndForget)
{
  nsCOMPtr<nsIConsoleService> console = do_GetService(NS_CONSOLESERVICE_CONTRACTID);
  ASSERT_TRUE(console);
  RefPtr<ConsoleReportCollector> reporter = new ConsoleReportCollector();
  const uint64_t windowID = 4711;
  uint32_t before = CountReports(console, windowID);
  nsTArray<nsString> params;
  reporter->AddConsoleReport(nsIScriptError::warningFlag,
    NS_LITERAL_CSTRING("bluefox54-console-gtest"), nsContentUtils::eDOM_PROPERTIES,
    NS_LITERAL_CSTRING("http://example.invalid/console54.js"), 17, 9,
    NS_LITERAL_CSTRING("EmptyGetElementByIdParam"), params);
  reporter->FlushReportsByWindowId(windowID, nsIConsoleReportCollector::ReportAction::Save);
  EXPECT_EQ(before + 1, CountReports(console, windowID));
  reporter->FlushReportsByWindowId(windowID);
  EXPECT_EQ(before + 2, CountReports(console, windowID));
  reporter->FlushReportsByWindowId(windowID);
  EXPECT_EQ(before + 2, CountReports(console, windowID));

  EXPECT_EQ(uint64_t(0), nsContentUtils::GetInnerWindowID(static_cast<nsIRequest*>(nullptr)));
  EXPECT_EQ(uint64_t(0), nsContentUtils::GetInnerWindowID(static_cast<nsILoadGroup*>(nullptr)));
}
