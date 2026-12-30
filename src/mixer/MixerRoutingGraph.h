#pragma once

#include "model/DawModel.h"

#include <cstdint>
#include <vector>

namespace sluga
{

struct ResolvedSendEdge
{
    int sendIndex = 0;
    int targetTrackIndex = -1; // -1 means Main bus
    bool preFader = false;
    bool bypassed = false;
    float levelDb = -60.0f;
    int pdcDelaySamples = 0;
    bool feedsSoloedTarget = false;
};

struct ResolvedChannelPlan
{
    int trackIndex = 0;
    juce::String trackId;
    int outputTrackIndex = -1; // -1 means Main bus; -2 means no audio output (VCA)
    int ownLatencySamples = 0;
    int arrivalLatencySamples = 0;
    int departureLatencySamples = 0;
    int outputPdcDelaySamples = 0;
    int listenPdcDelaySamples = 0;

    // Effective VCA contribution
    float vcaOffsetDb = 0.0f;
    bool vcaMuted = false;
    bool vcaSoloed = false;

    // Resolved Solo / Solo-Safe / Bus-Path / Dim-Solo / Listen-Bus state
    bool directlySoloed = false;
    bool downstreamOfSolo = false;
    bool audibleUnderSolo = true;
    bool soloMuted = false;       // Visually distinct from manual Track::muted
    float soloScaleLinear = 1.0f; // 1.0, dimSoloLinear, or 0.0
    bool routeToListenBus = false;

    std::vector<ResolvedSendEdge> sends;
};

struct MixerExecutionPlan
{
    // Topological levels: all track indices inside levels[L] are mutually independent
    // and safe to process in parallel across CPU cores.
    std::vector<std::vector<int>> parallelLevels;
    std::vector<ResolvedChannelPlan> channels;

    bool anySoloActive = false;
    int mainArrivalLatencySamples = 0;
    int listenArrivalLatencySamples = 0;
    bool hadCorruptCycle = false;
};

// Directed Acyclic Graph (DAG) router, feedback-cycle guard, full-path Plugin Delay Compensation (PDC),
// and Solo / Solo-Safe / Bus-Ancestor / VCA resolver for Sluga's Studio Console Mixer.
class MixerRoutingGraph
{
public:
    // Checks whether connecting sourceChannelId -> proposedTargetId (via output OR send)
    // would create a feedback cycle or invalid connection.
    // Returns true if rejected, populating reasonOut with a clear user-facing explanation.
    static bool wouldCreateCycle(const Project& project,
                                 const juce::String& sourceChannelId,
                                 const juce::String& proposedTargetId,
                                 juce::String& reasonOut);

    // Builds the full topological parallel execution plan, exact PDC delays across every
    // output and pre/post-fader send edge, VCA offsets, and Solo/Bus/FX visibility.
    static MixerExecutionPlan buildPlan(const Project& project,
                                        const std::vector<int>& perTrackInsertLatencies);
};

} // namespace sluga
