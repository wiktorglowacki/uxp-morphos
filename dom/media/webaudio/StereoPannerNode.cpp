/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include <algorithm>
#include "StereoPannerNode.h"
#include "mozilla/dom/StereoPannerNodeBinding.h"
#include "AudioNodeEngine.h"
#include "AudioNodeStream.h"
#include "AudioDestinationNode.h"
#include "AlignmentUtils.h"
#include "WebAudioUtils.h"
#include "PanningUtils.h"
#include "AudioParamTimeline.h"
#include "AudioParam.h"

namespace mozilla {
namespace dom {

using namespace std;

NS_IMPL_CYCLE_COLLECTION_INHERITED(StereoPannerNode, AudioNode, mPan)

NS_INTERFACE_MAP_BEGIN_CYCLE_COLLECTION(StereoPannerNode)
NS_INTERFACE_MAP_END_INHERITING(AudioNode)

NS_IMPL_ADDREF_INHERITED(StereoPannerNode, AudioNode)
NS_IMPL_RELEASE_INHERITED(StereoPannerNode, AudioNode)

class StereoPannerNodeEngine final : public AudioNodeEngine
{
public:
  StereoPannerNodeEngine(AudioNode* aNode,
                         AudioDestinationNode* aDestination)
    : AudioNodeEngine(aNode)
    , mDestination(aDestination->Stream())
    // Keep the default value in sync with the default value in
    // StereoPannerNode::StereoPannerNode.
    , mPan(0.f)
  {
  }

  enum Parameters {
    PAN
  };
  void RecvTimelineEvent(uint32_t aIndex,
                         AudioTimelineEvent& aEvent) override
  {
    MOZ_ASSERT(mDestination);
    WebAudioUtils::ConvertAudioTimelineEventToTicks(aEvent,
                                                    mDestination);

    switch (aIndex) {
    case PAN:
      mPan.InsertEvent<int64_t>(aEvent);
      break;
    default:
      NS_ERROR("Bad StereoPannerNode TimelineParameter");
    }
  }

  void GetGainValuesForPanning(float aPanning,
                               bool aMonoToStereo,
                               float& aLeftGain,
                               float& aRightGain)
  {
    // Clamp and normalize the panning in [0; 1]
    aPanning = std::min(std::max(aPanning, -1.f), 1.f);

    if (aPanning == mLastPanning && aMonoToStereo == mLastMonoToStereo) {
      aLeftGain = mLastGainL;
      aRightGain = mLastGainR;
      return;
    }

    float normalizedPanning = aPanning;
    if (aMonoToStereo) {
      normalizedPanning += 1;
      normalizedPanning /= 2;
    } else if (normalizedPanning <= 0) {
      normalizedPanning += 1;
    }

    aLeftGain  = cos(0.5 * M_PI * normalizedPanning);
    aRightGain = sin(0.5 * M_PI * normalizedPanning);

    mLastPanning = aPanning;
    mLastMonoToStereo = aMonoToStereo;
    mLastGainL = aLeftGain;
    mLastGainR = aRightGain;
  }

  virtual void ProcessBlock(AudioNodeStream* aStream,
                            GraphTime aFrom,
                            const AudioBlock& aInput,
                            AudioBlock* aOutput,
                            bool *aFinished) override
  {
    // The output of this node is always stereo, no matter what the inputs are.
    MOZ_ASSERT(aInput.ChannelCount() <= 2);

    if (aInput.IsNull()) {
      // If input is silent, so is the output
      aOutput->SetNull(WEBAUDIO_BLOCK_SIZE);
      return;
    }

    bool monoToStereo = aInput.ChannelCount() == 1;
    float panning = 0.0f;
    bool constantPan = false;
    float values[WEBAUDIO_BLOCK_SIZE];

    if (mPan.HasSimpleValue()) {
      panning = mPan.GetValue();
      constantPan = true;
    } else {
      StreamTime tick = mDestination->GraphTimeToStreamTime(aFrom);
      if (mPan.GetConstantValue(tick, &panning)) {
        mPan.SetComputedValue(panning);
        constantPan = true;
      } else {
        mPan.GetValuesAtTime(tick, values, WEBAUDIO_BLOCK_SIZE);
        panning = values[0];
        constantPan = std::all_of(values + 1,
                                  values + WEBAUDIO_BLOCK_SIZE,
                                  [panning](float aPan) { return aPan == panning; });
      }
    }

    if (constantPan) {
      // Mono pan==0 only skips the -3 dB equal-power law when unautomated.
      if (panning == 0.0f &&
          (aInput.ChannelCount() == 2 || mPan.HasSimpleValue())) {
        if (aInput.ChannelCount() == 2) {
          *aOutput = aInput;
        } else {
          MOZ_ASSERT(aInput.ChannelCount() == 1);
          aOutput->AllocateChannels(2);
          GainMonoToStereo(aInput, aOutput, aInput.mVolume, aInput.mVolume);
        }
        return;
      }

      aOutput->AllocateChannels(2);
      float gainL, gainR;
      GetGainValuesForPanning(panning, monoToStereo, gainL, gainR);
      ApplyStereoPanning(aInput, aOutput, gainL, gainR, panning <= 0);
      // The stereo dry side also needs the input volume.
      aOutput->mVolume = aInput.mVolume;
      return;
    }

    aOutput->AllocateChannels(2);
    float computedGain[2*WEBAUDIO_BLOCK_SIZE + 4];
    bool onLeft[WEBAUDIO_BLOCK_SIZE];

    float* alignedComputedGain = ALIGNED16(computedGain);
    ASSERT_ALIGNED16(alignedComputedGain);
    float left, right;
    for (size_t counter = 0; counter < WEBAUDIO_BLOCK_SIZE; ++counter) {
      if (counter == 0 || values[counter] != values[counter - 1]) {
        GetGainValuesForPanning(values[counter], monoToStereo, left, right);
      }

      alignedComputedGain[counter] = left;
      alignedComputedGain[WEBAUDIO_BLOCK_SIZE + counter] = right;
      onLeft[counter] = values[counter] <= 0;
    }

    // Apply the gain to the output buffer
    ApplyStereoPanning(aInput, aOutput, alignedComputedGain, &alignedComputedGain[WEBAUDIO_BLOCK_SIZE], onLeft);
    aOutput->mVolume = aInput.mVolume;
  }

  virtual size_t SizeOfIncludingThis(MallocSizeOf aMallocSizeOf) const override
  {
    return aMallocSizeOf(this) + SizeOfExcludingThis(aMallocSizeOf);
  }

  AudioNodeStream* mDestination;
  AudioParamTimeline mPan;
  float mLastPanning = 2.0f;
  float mLastGainL = 0.0f;
  float mLastGainR = 0.0f;
  bool mLastMonoToStereo = false;
};

StereoPannerNode::StereoPannerNode(AudioContext* aContext)
  : AudioNode(aContext,
              2,
              ChannelCountMode::Clamped_max,
              ChannelInterpretation::Speakers)
  , mPan(new AudioParam(this, StereoPannerNodeEngine::PAN, 0.f, "pan"))
{
  StereoPannerNodeEngine* engine = new StereoPannerNodeEngine(this, aContext->Destination());
  mStream = AudioNodeStream::Create(aContext, engine,
                                    AudioNodeStream::NO_STREAM_FLAGS,
                                    aContext->Graph());
}

/* static */ already_AddRefed<StereoPannerNode>
StereoPannerNode::Create(AudioContext& aAudioContext,
                         const StereoPannerOptions& aOptions,
                         ErrorResult& aRv)
{
  if (aAudioContext.CheckClosed(aRv)) {
    return nullptr;
  }

  RefPtr<StereoPannerNode> audioNode = new StereoPannerNode(&aAudioContext);

  audioNode->Initialize(aOptions, aRv);
  if (NS_WARN_IF(aRv.Failed())) {
    return nullptr;
  }

  audioNode->Pan()->SetValue(aOptions.mPan);
  return audioNode.forget();
}

size_t
StereoPannerNode::SizeOfExcludingThis(MallocSizeOf aMallocSizeOf) const
{
  size_t amount = AudioNode::SizeOfExcludingThis(aMallocSizeOf);
  amount += mPan->SizeOfIncludingThis(aMallocSizeOf);
  return amount;
}

size_t
StereoPannerNode::SizeOfIncludingThis(MallocSizeOf aMallocSizeOf) const
{
  return aMallocSizeOf(this) + SizeOfExcludingThis(aMallocSizeOf);
}

JSObject*
StereoPannerNode::WrapObject(JSContext* aCx, JS::Handle<JSObject*> aGivenProto)
{
  return StereoPannerNodeBinding::Wrap(aCx, this, aGivenProto);
}

} // namespace dom
} // namespace mozilla
