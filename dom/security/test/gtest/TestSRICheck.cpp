/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "gtest/gtest.h"

#include "mozilla/ConsoleReportCollector.h"
#include "mozilla/Preferences.h"
#include "mozilla/dom/SRICheck.h"
#include "mozilla/dom/SRIMetadata.h"

#include <string.h>

using namespace mozilla;
using namespace mozilla::dom;

static const uint32_t kEmptySummaryLength =
  sizeof(int8_t) + sizeof(uint32_t);

TEST(SRICheckDataVerifier, UnalignedEmptySummary)
{
  ASSERT_EQ(kEmptySummaryLength,
            SRICheckDataVerifier::EmptyDataSummaryLength());
  uint8_t storage[kEmptySummaryLength + 1];
  uint8_t* summary = storage + 1;
  ASSERT_EQ(NS_OK, SRICheckDataVerifier::ExportEmptyDataSummary(
                     SRICheckDataVerifier::EmptyDataSummaryLength(), summary));

  uint32_t length = 0;
  ASSERT_EQ(NS_OK, SRICheckDataVerifier::DataSummaryLength(
                     SRICheckDataVerifier::EmptyDataSummaryLength(), summary,
                     &length));
  EXPECT_EQ(SRICheckDataVerifier::EmptyDataSummaryLength(), length);
}

TEST(SRICheckDataVerifier, RejectsOverflowingSummaryLength)
{
  uint8_t summary[kEmptySummaryLength] = {};
  uint32_t encodedLength = uint32_t(-1);
  memcpy(summary + 1, &encodedLength, sizeof(encodedLength));

  uint32_t length = 0;
  EXPECT_EQ(NS_ERROR_SRI_IMPORT, SRICheckDataVerifier::DataSummaryLength(
                                   sizeof(summary), summary, &length));
  EXPECT_EQ(0u, length);
}

TEST(SRICheckDataVerifier, InvalidMetadataUsesEmptySummary)
{
  bool sriWasEnabled = Preferences::GetBool("security.sri.enable", false);
  ASSERT_EQ(NS_OK, Preferences::SetBool("security.sri.enable", true));

  SRIMetadata metadata(NS_LITERAL_CSTRING("rot13-invalid"));
  RefPtr<ConsoleReportCollector> reporter = new ConsoleReportCollector();
  SRICheckDataVerifier verifier(metadata, EmptyCString(), reporter);

  EXPECT_EQ(SRICheckDataVerifier::EmptyDataSummaryLength(),
            verifier.DataSummaryLength());

  uint8_t summary[kEmptySummaryLength + 32] = {};
  summary[0] = 1;
  uint32_t encodedLength = 32;
  memcpy(summary + 1, &encodedLength, sizeof(encodedLength));
  EXPECT_EQ(NS_OK, verifier.ImportDataSummary(sizeof(summary), summary));
  EXPECT_TRUE(verifier.IsComplete());

  uint32_t bytecodeOffset = 0;
  EXPECT_EQ(NS_OK, SRICheckDataVerifier::DataSummaryLength(
                     sizeof(summary), summary, &bytecodeOffset));
  EXPECT_EQ(sizeof(summary), bytecodeOffset);

  EXPECT_EQ(NS_OK,
            Preferences::SetBool("security.sri.enable", sriWasEnabled));
}
