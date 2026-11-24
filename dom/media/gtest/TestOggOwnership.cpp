/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "gtest/gtest.h"
#include "OggCodecState.h"

using namespace mozilla;

namespace {

ogg_packet* OwnedPacket()
{
  ogg_packet* packet = new ogg_packet();
  packet->bytes = 1;
  packet->packet = new unsigned char[1]();
  return packet;
}

class OggOwnershipState final : public OggCodecState
{
public:
  explicit OggOwnershipState(ogg_page* aPage)
    : OggCodecState(aPage, true)
  {
    MOZ_RELEASE_ASSERT(ogg_stream_init(&mState, mSerial) == 0);
  }

  void BufferPackets()
  {
    mUnstamped.AppendElement(OwnedPacket());
    mUnstamped.AppendElement(OwnedPacket());
    mPackets.Append(OwnedPacket());
    mPackets.Append(OwnedPacket());
  }

  uint32_t UnstampedCount() const { return mUnstamped.Length(); }
};

} // namespace

TEST(OggOwnership, SuccessfulResetDrainsBothPacketStores)
{
  unsigned char header[27] = {};
  ogg_page page = {header, sizeof(header), nullptr, 0};
  OggOwnershipState state(&page);
  state.BufferPackets();
  ASSERT_TRUE(state.IsPacketReady());
  ASSERT_EQ(2u, state.UnstampedCount());

  EXPECT_EQ(NS_OK, state.Reset());
  EXPECT_FALSE(state.IsPacketReady());
  EXPECT_EQ(0u, state.UnstampedCount());
  EXPECT_EQ(NS_OK, state.Reset());
}

TEST(OggOwnership, InvalidLibraryStateStillDrainsBothPacketStores)
{
  unsigned char header[27] = {};
  ogg_page page = {header, sizeof(header), nullptr, 0};
  OggOwnershipState state(&page);
  state.BufferPackets();
  // libogg clears its stream state when body/lacing allocation fails.
  ASSERT_EQ(0, ogg_stream_clear(&state.mState));

  EXPECT_EQ(NS_ERROR_FAILURE, state.Reset());
  EXPECT_FALSE(state.IsPacketReady());
  EXPECT_EQ(0u, state.UnstampedCount());
  EXPECT_EQ(NS_ERROR_FAILURE, state.Reset());
}

TEST(OggOwnership, BaseHeaderDecoderConsumesItsPacket)
{
  unsigned char header[27] = {};
  ogg_page page = {header, sizeof(header), nullptr, 0};
  OggOwnershipState state(&page);
  EXPECT_FALSE(state.DoneReadingHeaders());
  // Leak-checking runners also verify ownership of the packet and its data.
  EXPECT_TRUE(state.DecodeHeader(OwnedPacket()));
  EXPECT_TRUE(state.DoneReadingHeaders());
}

TEST(OggOwnership, InvalidCodecHeadersReleaseTransferredPackets)
{
  unsigned char header[27] = {};
  ogg_page page = {header, sizeof(header), nullptr, 0};
  OggCodecState* states[] = {
    new TheoraState(&page), new VorbisState(&page), new OpusState(&page),
    new FlacState(&page), new SkeletonState(&page)
  };
  for (OggCodecState* state : states) {
    ASSERT_EQ(0, ogg_stream_init(&state->mState, state->mSerial));
    EXPECT_FALSE(state->DecodeHeader(OwnedPacket()));
    // Match the demuxer's failed-header path before destroying codec state.
    state->Deactivate();
    delete state;
  }
}
