#include "mixer/MixerRoutingGraph.h"

#include <algorithm>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace sluga
{

namespace
{

int resolveAudioTargetIndex(const Project& project,
                            const std::unordered_map<juce::String, int>& idToIdx,
                            const juce::String& targetId)
{
    if (targetId.isEmpty() || targetId == kMainChannelId)
        return -1; // Main bus

    auto it = idToIdx.find(targetId);
    if (it == idToIdx.end())
        return -1; // Missing target falls back safely to Main

    const int idx = it->second;
    if (project.tracks[static_cast<size_t>(idx)].type == TrackType::Vca)
        return -1; // VCA never accepts audio
    return idx;
}

} // namespace

bool MixerRoutingGraph::wouldCreateCycle(const Project& project,
                                         const juce::String& sourceChannelId,
                                         const juce::String& proposedTargetId,
                                         juce::String& reasonOut)
{
    reasonOut.clear();

    if (sourceChannelId.isEmpty())
        return false;

    if (proposedTargetId.isEmpty() || proposedTargetId == kMainChannelId)
        return false; // Routing to Main sink can never form a cycle

    const Track* srcTrack = project.findTrackById(sourceChannelId);
    const Track* dstTrack = project.findTrackById(proposedTargetId);
    if (srcTrack == nullptr)
        return false;
    if (dstTrack == nullptr)
    {
        reasonOut = "Odredisni kanal nije pronadjen u projektu.";
        return true;
    }

    if (srcTrack->type == TrackType::Vca)
    {
        reasonOut = "VCA kanal upravlja samo razinom dodijeljenih kanala i ne salje audio signal.";
        return true;
    }
    if (dstTrack->type == TrackType::Vca)
    {
        reasonOut = "Nije moguce usmjeriti audio signal u VCA kanal '" + dstTrack->name
                  + "' jer VCA nema vlastiti audio tok.";
        return true;
    }

    if (sourceChannelId == proposedTargetId)
    {
        reasonOut = "Veza odbijena: kanal '" + srcTrack->name
                  + "' ne moze biti usmjeren sam na sebe (povratna petlja).";
        return true;
    }

    std::unordered_map<juce::String, int> idToIdx;
    idToIdx.reserve(project.tracks.size());
    for (size_t i = 0; i < project.tracks.size(); ++i)
        idToIdx[project.tracks[i].id] = static_cast<int>(i);

    const int srcIdx = idToIdx[sourceChannelId];
    const int dstIdx = idToIdx[proposedTargetId];
    const size_t n = project.tracks.size();

    // BFS from dstIdx along all existing outgoing audio edges (main outputs + sends)
    // to check if srcIdx is reachable (which would close a feedback cycle).
    std::vector<int> parent(n, -1);
    std::vector<bool> visited(n, false);
    std::queue<int> q;
    visited[static_cast<size_t>(dstIdx)] = true;
    q.push(dstIdx);

    bool foundCycle = false;
    while (!q.empty() && !foundCycle)
    {
        const int u = q.front();
        q.pop();

        const auto& tr = project.tracks[static_cast<size_t>(u)];
        if (tr.type == TrackType::Vca)
            continue;

        auto inspectNeighbor = [&](int v) {
            if (v < 0 || v >= static_cast<int>(n))
                return;
            if (v == srcIdx)
            {
                parent[static_cast<size_t>(v)] = u;
                foundCycle = true;
                return;
            }
            if (!visited[static_cast<size_t>(v)])
            {
                visited[static_cast<size_t>(v)] = true;
                parent[static_cast<size_t>(v)] = u;
                q.push(v);
            }
        };

        inspectNeighbor(resolveAudioTargetIndex(project, idToIdx, tr.outputTargetId));
        for (const auto& snd : tr.sends)
        {
            // Check all configured sends (even if temporarily bypassed, toggling bypass must remain acyclic!)
            inspectNeighbor(resolveAudioTargetIndex(project, idToIdx, snd.targetChannelId));
        }
    }

    if (!foundCycle)
        return false;

    // Reconstruct human-readable feedback cycle chain: src -> dst -> ... -> src
    std::vector<juce::String> chain;
    chain.push_back(project.tracks[static_cast<size_t>(srcIdx)].name);
    int cur = parent[static_cast<size_t>(srcIdx)];
    int guard = 0;
    while (cur >= 0 && cur != dstIdx && guard < static_cast<int>(n) + 2)
    {
        chain.push_back(project.tracks[static_cast<size_t>(cur)].name);
        cur = parent[static_cast<size_t>(cur)];
        ++guard;
    }
    chain.push_back(project.tracks[static_cast<size_t>(dstIdx)].name);
    chain.push_back(project.tracks[static_cast<size_t>(srcIdx)].name);
    std::reverse(chain.begin(), chain.end());

    juce::String pathStr;
    for (size_t i = 0; i < chain.size(); ++i)
    {
        if (i > 0)
            pathStr += " -> ";
        pathStr += chain[i];
    }

    reasonOut = "Veza odbijena: stvara audio povratnu petlju (" + pathStr
              + "). Usmjereni graf miksera ne dopusta petlje kako bi se sprijecio feedback i ocuvala tocna kompenzacija latencije.";
    return true;
}

MixerExecutionPlan MixerRoutingGraph::buildPlan(const Project& project,
                                                const std::vector<int>& perTrackInsertLatencies)
{
    MixerExecutionPlan plan;
    const size_t n = project.tracks.size();
    plan.channels.resize(n);

    if (n == 0)
        return plan;

    std::unordered_map<juce::String, int> idToIdx;
    idToIdx.reserve(n);
    for (size_t i = 0; i < n; ++i)
        idToIdx[project.tracks[i].id] = static_cast<int>(i);

    // 1. Initialize per-channel metadata, VCA linkage, and adjacency lists
    std::vector<std::vector<int>> adj(n);
    std::vector<int> inDegree(n, 0);

    for (size_t i = 0; i < n; ++i)
    {
        const auto& tr = project.tracks[i];
        auto& ch = plan.channels[i];
        ch.trackIndex = static_cast<int>(i);
        ch.trackId = tr.id;
        ch.ownLatencySamples = (i < perTrackInsertLatencies.size())
            ? std::max(0, perTrackInsertLatencies[i])
            : 0;

        // Resolve assigned VCA channel (if any)
        if (tr.type != TrackType::Vca && tr.vcaChannelId.isNotEmpty())
        {
            if (auto it = idToIdx.find(tr.vcaChannelId); it != idToIdx.end())
            {
                const auto& vca = project.tracks[static_cast<size_t>(it->second)];
                if (vca.type == TrackType::Vca)
                {
                    ch.vcaOffsetDb = vca.volumeDb;
                    ch.vcaMuted = vca.muted;
                    ch.vcaSoloed = vca.soloed;
                }
            }
        }

        if (tr.type == TrackType::Vca)
        {
            ch.outputTrackIndex = -2; // Control only, no audio output
            continue;
        }

        // Main output edge
        int outIdx = resolveAudioTargetIndex(project, idToIdx, tr.outputTargetId);
        if (outIdx == static_cast<int>(i))
            outIdx = -1; // Guard self-loop
        ch.outputTrackIndex = outIdx;

        auto addEdge = [&](int dst) {
            if (dst < 0 || dst >= static_cast<int>(n) || dst == static_cast<int>(i))
                return;
            auto& list = adj[i];
            if (std::find(list.begin(), list.end(), dst) == list.end())
            {
                list.push_back(dst);
                ++inDegree[static_cast<size_t>(dst)];
            }
        };

        addEdge(outIdx);

        // Send edges
        ch.sends.reserve(tr.sends.size());
        for (size_t si = 0; si < tr.sends.size(); ++si)
        {
            const auto& snd = tr.sends[si];
            int dstIdx = resolveAudioTargetIndex(project, idToIdx, snd.targetChannelId);
            if (dstIdx == static_cast<int>(i))
                continue;

            ResolvedSendEdge edge;
            edge.sendIndex = static_cast<int>(si);
            edge.targetTrackIndex = dstIdx;
            edge.preFader = snd.preFader;
            edge.bypassed = snd.bypassed;
            edge.levelDb = snd.levelDb;
            ch.sends.push_back(edge);

            if (!snd.bypassed)
                addEdge(dstIdx);
        }
    }

    // 2. Kahn's topological layering into mutually independent parallel levels
    std::vector<int> currentLevel;
    currentLevel.reserve(n);
    for (size_t i = 0; i < n; ++i)
    {
        if (inDegree[i] == 0)
            currentLevel.push_back(static_cast<int>(i));
    }

    size_t placedCount = 0;
    while (!currentLevel.empty())
    {
        plan.parallelLevels.push_back(currentLevel);
        placedCount += currentLevel.size();

        std::vector<int> nextLevel;
        for (int u : currentLevel)
        {
            for (int v : adj[static_cast<size_t>(u)])
            {
                if (--inDegree[static_cast<size_t>(v)] == 0)
                    nextLevel.push_back(v);
            }
        }
        currentLevel = std::move(nextLevel);
    }

    // Defensive fallback if an externally corrupted JSON project contained a cycle:
    // place remaining nodes in one final level and break cyclic back-edges to Main.
    if (placedCount < n)
    {
        plan.hadCorruptCycle = true;
        std::vector<bool> placed(n, false);
        for (const auto& lvl : plan.parallelLevels)
            for (int u : lvl)
                placed[static_cast<size_t>(u)] = true;

        std::vector<int> leftover;
        for (size_t i = 0; i < n; ++i)
        {
            if (!placed[i])
            {
                leftover.push_back(static_cast<int>(i));
                plan.channels[i].outputTrackIndex = -1;
                plan.channels[i].sends.clear();
            }
        }
        if (!leftover.empty())
            plan.parallelLevels.push_back(std::move(leftover));
    }

    // 3. Exact Full-Path Plugin Delay Compensation (PDC) across all outputs AND pre/post-fader sends
    //    departure(u) = arrival(u) + ownLatency(u)
    //    arrival(v)   = max_{e=(u->v)} departure(u)
    //    edgeDelay(e) = arrival(v) - departure(u)
    plan.mainArrivalLatencySamples = 0;
    for (const auto& lvl : plan.parallelLevels)
    {
        for (int u : lvl)
        {
            auto& ch = plan.channels[static_cast<size_t>(u)];
            if (ch.outputTrackIndex == -2)
                continue; // VCA has no audio latency propagation

            ch.departureLatencySamples = ch.arrivalLatencySamples + ch.ownLatencySamples;

            auto propagate = [&](int dst) {
                if (dst == -1)
                    plan.mainArrivalLatencySamples = std::max(plan.mainArrivalLatencySamples, ch.departureLatencySamples);
                else if (dst >= 0 && dst < static_cast<int>(n))
                    plan.channels[static_cast<size_t>(dst)].arrivalLatencySamples = std::max(
                        plan.channels[static_cast<size_t>(dst)].arrivalLatencySamples,
                        ch.departureLatencySamples);
            };

            propagate(ch.outputTrackIndex);
            for (const auto& snd : ch.sends)
                if (!snd.bypassed)
                    propagate(snd.targetTrackIndex);
        }
    }

    for (size_t i = 0; i < n; ++i)
    {
        auto& ch = plan.channels[i];
        if (ch.outputTrackIndex == -2)
            continue;

        const int outArrival = (ch.outputTrackIndex == -1)
            ? plan.mainArrivalLatencySamples
            : plan.channels[static_cast<size_t>(ch.outputTrackIndex)].arrivalLatencySamples;
        ch.outputPdcDelaySamples = std::max(0, outArrival - ch.departureLatencySamples);

        for (auto& snd : ch.sends)
        {
            if (snd.bypassed)
            {
                snd.pdcDelaySamples = 0;
                continue;
            }
            const int dstArrival = (snd.targetTrackIndex == -1)
                ? plan.mainArrivalLatencySamples
                : plan.channels[static_cast<size_t>(snd.targetTrackIndex)].arrivalLatencySamples;
            snd.pdcDelaySamples = std::max(0, dstArrival - ch.departureLatencySamples);
        }
    }

    // 4. Solo / Solo-Safe / Bus-Path Preservation / Dim-Solo / Listen-Bus resolution
    bool anySolo = false;
    for (size_t i = 0; i < n; ++i)
    {
        const auto& tr = project.tracks[i];
        auto& ch = plan.channels[i];
        ch.directlySoloed = (tr.type != TrackType::Vca) && (tr.soloed || ch.vcaSoloed);
        if (ch.directlySoloed)
            anySolo = true;
    }
    plan.anySoloActive = anySolo;

    if (anySolo)
    {
        // Forward propagate from every directly soloed channel to ALL buses & FX buses it routes/sends through,
        // so soloing a track keeps every bus along its path audible!
        std::queue<int> sq;
        for (size_t i = 0; i < n; ++i)
        {
            if (plan.channels[i].directlySoloed)
                sq.push(static_cast<int>(i));
        }

        while (!sq.empty())
        {
            const int u = sq.front();
            sq.pop();
            const auto& ch = plan.channels[static_cast<size_t>(u)];

            auto markDownstream = [&](int dst) {
                if (dst >= 0 && dst < static_cast<int>(n) && !plan.channels[static_cast<size_t>(dst)].downstreamOfSolo)
                {
                    plan.channels[static_cast<size_t>(dst)].downstreamOfSolo = true;
                    sq.push(dst);
                }
            };

            markDownstream(ch.outputTrackIndex);
            for (const auto& snd : ch.sends)
                if (!snd.bypassed)
                    markDownstream(snd.targetTrackIndex);
        }

        // Also if a BUS itself is soloed, keep all upstream tracks feeding that bus audible!
        std::vector<std::vector<int>> revAdj(n);
        for (size_t u = 0; u < n; ++u)
        {
            const auto& ch = plan.channels[u];
            if (ch.outputTrackIndex >= 0 && ch.outputTrackIndex < static_cast<int>(n))
                revAdj[static_cast<size_t>(ch.outputTrackIndex)].push_back(static_cast<int>(u));
        }
        std::vector<bool> upstreamOfSoloBus(n, false);
        std::queue<int> uq;
        for (size_t i = 0; i < n; ++i)
        {
            const auto& tr = project.tracks[i];
            if (plan.channels[i].directlySoloed && (tr.type == TrackType::Bus || tr.type == TrackType::Fx))
                uq.push(static_cast<int>(i));
        }
        while (!uq.empty())
        {
            const int v = uq.front();
            uq.pop();
            for (int u : revAdj[static_cast<size_t>(v)])
            {
                if (!upstreamOfSoloBus[static_cast<size_t>(u)])
                {
                    upstreamOfSoloBus[static_cast<size_t>(u)] = true;
                    uq.push(u);
                }
            }
        }

        const bool listenExclusive = project.listenBus.enabled && project.listenBus.soloThroughListenBus;
        const float dimLinear = project.dimSoloEnabled
            ? mixer_math::faderDbToLinear(project.mixerSettings.dimSoloLevelDb)
            : 0.0f;

        plan.listenArrivalLatencySamples = 0;
        for (size_t i = 0; i < n; ++i)
        {
            const auto& tr = project.tracks[i];
            auto& ch = plan.channels[i];
            if (tr.type == TrackType::Vca)
                continue;

            const bool isSoloTarget = ch.directlySoloed || ch.downstreamOfSolo || upstreamOfSoloBus[i] || tr.soloSafe;
            ch.routeToListenBus = listenExclusive && ch.directlySoloed;
            if (ch.routeToListenBus)
                plan.listenArrivalLatencySamples = std::max(plan.listenArrivalLatencySamples, ch.departureLatencySamples);

            if (listenExclusive)
            {
                // Solo through Listen Bus: Main keeps full mix (or dimmed if listenBus.dimActive),
                // while Listen Bus plays soloed channels separately.
                ch.audibleUnderSolo = true;
                ch.soloMuted = false;
                ch.soloScaleLinear = 1.0f;
            }
            else
            {
                ch.audibleUnderSolo = isSoloTarget;
                ch.soloMuted = !isSoloTarget && !tr.muted && !ch.vcaMuted;
                ch.soloScaleLinear = isSoloTarget ? 1.0f : dimLinear;
            }

            for (auto& snd : ch.sends)
            {
                if (snd.targetTrackIndex >= 0 && snd.targetTrackIndex < static_cast<int>(n))
                {
                    const auto& dstCh = plan.channels[static_cast<size_t>(snd.targetTrackIndex)];
                    snd.feedsSoloedTarget = dstCh.directlySoloed || upstreamOfSoloBus[static_cast<size_t>(snd.targetTrackIndex)];
                }
                else
                {
                    snd.feedsSoloedTarget = false;
                }
            }
        }

        for (size_t i = 0; i < n; ++i)
        {
            auto& ch = plan.channels[i];
            ch.listenPdcDelaySamples = ch.routeToListenBus
                ? std::max(0, plan.listenArrivalLatencySamples - ch.departureLatencySamples)
                : 0;
        }
    }
    else
    {
        for (auto& ch : plan.channels)
        {
            ch.audibleUnderSolo = true;
            ch.soloMuted = false;
            ch.soloScaleLinear = 1.0f;
            ch.routeToListenBus = false;
            ch.listenPdcDelaySamples = 0;
            for (auto& snd : ch.sends)
                snd.feedsSoloedTarget = false;
        }
    }

    return plan;
}

} // namespace sluga
