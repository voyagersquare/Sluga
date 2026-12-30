#include "model/ProjectSerializer.h"
#include "services/FileUtils.h"

namespace sluga
{

namespace
{

juce::var serializeClip(const Clip& c, const juce::File& relativeBaseDir)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty("id", c.id);
    obj->setProperty("name", c.name);
    obj->setProperty("type", static_cast<int>(c.type));
    obj->setProperty("startBeat", c.startBeat);
    obj->setProperty("lengthBeats", c.lengthBeats);
    obj->setProperty("loopLengthBeats", c.loopLengthBeats);
    obj->setProperty("looping", c.looping);
    obj->setProperty("muted", c.muted);
    obj->setProperty("colour", c.colour.toString());
    obj->setProperty("gainDb", c.gainDb);
    obj->setProperty("fadeInBeats", c.fadeInBeats);
    obj->setProperty("fadeOutBeats", c.fadeOutBeats);

    juce::String storedAudioPath = c.audio.sourceFilePath;
    if (storedAudioPath.isNotEmpty() && relativeBaseDir != juce::File())
    {
        const auto resolved = FileUtils::resolveMediaPath(storedAudioPath, relativeBaseDir);
        storedAudioPath = FileUtils::makeRelativeIfInside(resolved, relativeBaseDir);
    }
    obj->setProperty("audioFilePath", storedAudioPath);

    juce::Array<juce::var> notesArr;
    for (const auto& n : c.notes)
    {
        auto* nObj = new juce::DynamicObject();
        nObj->setProperty("s", n.startBeat);
        nObj->setProperty("l", n.lengthBeats);
        nObj->setProperty("p", n.pitch);
        nObj->setProperty("v", n.velocity);
        nObj->setProperty("pr", n.probability);
        notesArr.add(juce::var(nObj));
    }
    obj->setProperty("notes", notesArr);

    // Format v3: Warp & Timestretch state
    obj->setProperty("warpEnabled", c.warpEnabled);
    obj->setProperty("startTimeSeconds", c.startTimeSeconds);
    obj->setProperty("sourceBpm", c.sourceBpm);

    auto* wpObj = new juce::DynamicObject();
    wpObj->setProperty("mode", static_cast<int>(c.warpParams.mode));
    wpObj->setProperty("resolvedAutoMode", static_cast<int>(c.warpParams.resolvedAutoMode));
    wpObj->setProperty("pitchSemitones", c.warpParams.pitchSemitones);
    wpObj->setProperty("pitchCents", c.warpParams.pitchCents);
    wpObj->setProperty("beatsPreserve", static_cast<int>(c.warpParams.beatsPreserve));
    wpObj->setProperty("beatsLoopMode", static_cast<int>(c.warpParams.beatsLoopMode));
    wpObj->setProperty("beatsEnvelope", c.warpParams.beatsEnvelope);
    wpObj->setProperty("tonesGrainSizeMs", c.warpParams.tonesGrainSizeMs);
    wpObj->setProperty("textureGrainSizeMs", c.warpParams.textureGrainSizeMs);
    wpObj->setProperty("textureFluctuation", c.warpParams.textureFluctuation);
    wpObj->setProperty("formantsPercent", c.warpParams.formantsPercent);
    wpObj->setProperty("formantEnvelope", c.warpParams.formantEnvelope);
    wpObj->setProperty("transientSensitivity", c.warpParams.transientSensitivity);
    obj->setProperty("warpParams", juce::var(wpObj));

    if (!c.warpMap.empty())
    {
        auto* wmObj = new juce::DynamicObject();
        wmObj->setProperty("sourceSampleRate", c.warpMap.getSourceSampleRate());
        wmObj->setProperty("nominalBpm", c.warpMap.getNominalBpm());
        wmObj->setProperty("totalSourceSamples", static_cast<juce::int64>(c.warpMap.getTotalSourceSamples()));
        wmObj->setProperty("boundsLocked", c.warpMap.areBoundsLocked());
        juce::Array<juce::var> mkArr;
        for (const auto& mk : c.warpMap.getMarkers())
        {
            auto* mObj = new juce::DynamicObject();
            mObj->setProperty("s", static_cast<juce::int64>(mk.sourceSample));
            mObj->setProperty("b", mk.beatPosition);
            mObj->setProperty("lk", mk.locked);
            mkArr.add(juce::var(mObj));
        }
        wmObj->setProperty("markers", mkArr);
        obj->setProperty("warpMap", juce::var(wmObj));
    }

    return juce::var(obj);
}

Clip deserializeClip(const juce::var& v)
{
    Clip c;
    c.id = v.getProperty("id", makeUniqueId("clip")).toString();
    c.name = v.getProperty("name", "Clip").toString();
    c.type = static_cast<ClipType>(static_cast<int>(v.getProperty("type", 0)));
    c.startBeat = static_cast<double>(v.getProperty("startBeat", 0.0));
    c.lengthBeats = static_cast<double>(v.getProperty("lengthBeats", 4.0));
    c.loopLengthBeats = static_cast<double>(v.getProperty("loopLengthBeats", c.lengthBeats));
    c.looping = static_cast<bool>(v.getProperty("looping", true));
    c.muted = static_cast<bool>(v.getProperty("muted", false));
    c.colour = juce::Colour::fromString(v.getProperty("colour", "ff38bdf8").toString());
    c.gainDb = static_cast<float>(v.getProperty("gainDb", 0.0));
    c.fadeInBeats = static_cast<double>(v.getProperty("fadeInBeats", 0.0));
    c.fadeOutBeats = static_cast<double>(v.getProperty("fadeOutBeats", 0.0));
    c.audio.sourceFilePath = v.getProperty("audioFilePath", "").toString();

    if (auto* arr = v.getProperty("notes", {}).getArray())
    {
        for (const auto& item : *arr)
        {
            MidiNote n;
            n.startBeat = static_cast<double>(item.getProperty("s", 0.0));
            n.lengthBeats = static_cast<double>(item.getProperty("l", 0.5));
            n.pitch = static_cast<int>(item.getProperty("p", 60));
            n.velocity = static_cast<float>(item.getProperty("v", 0.85));
            n.probability = static_cast<float>(item.getProperty("pr", 1.0));
            c.notes.push_back(n);
        }
    }

    // Format v3 (backwards-compatible defaults for v1/v2 projects)
    c.warpEnabled = static_cast<bool>(v.getProperty("warpEnabled", true));
    c.startTimeSeconds = std::max(0.0, static_cast<double>(v.getProperty("startTimeSeconds", 0.0)));
    c.sourceBpm = std::clamp(static_cast<double>(v.getProperty("sourceBpm", 120.0)), kMinProjectBpm, kMaxProjectBpm);

    const auto wpVar = v.getProperty("warpParams", {});
    if (wpVar.isObject())
    {
        c.warpParams.mode = static_cast<WarpMode>(std::clamp(static_cast<int>(wpVar.getProperty("mode", static_cast<int>(WarpMode::Auto))), 0, 6));
        c.warpParams.resolvedAutoMode = static_cast<WarpMode>(std::clamp(static_cast<int>(wpVar.getProperty("resolvedAutoMode", static_cast<int>(WarpMode::Complex))), 0, 5));
        c.warpParams.pitchSemitones = std::clamp(static_cast<double>(wpVar.getProperty("pitchSemitones", 0.0)), kMinPitchSemitones, kMaxPitchSemitones);
        c.warpParams.pitchCents = std::clamp(static_cast<double>(wpVar.getProperty("pitchCents", 0.0)), -100.0, 100.0);
        c.warpParams.beatsPreserve = static_cast<BeatsPreserve>(std::clamp(static_cast<int>(wpVar.getProperty("beatsPreserve", 0)), 0, 4));
        c.warpParams.beatsLoopMode = static_cast<BeatsLoopMode>(std::clamp(static_cast<int>(wpVar.getProperty("beatsLoopMode", 1)), 0, 2));
        c.warpParams.beatsEnvelope = std::clamp(static_cast<float>(wpVar.getProperty("beatsEnvelope", 100.0)), 0.0f, 100.0f);
        c.warpParams.tonesGrainSizeMs = std::clamp(static_cast<float>(wpVar.getProperty("tonesGrainSizeMs", 30.0)), 12.0f, 100.0f);
        c.warpParams.textureGrainSizeMs = std::clamp(static_cast<float>(wpVar.getProperty("textureGrainSizeMs", 60.0)), 15.0f, 260.0f);
        c.warpParams.textureFluctuation = std::clamp(static_cast<float>(wpVar.getProperty("textureFluctuation", 25.0)), 0.0f, 100.0f);
        c.warpParams.formantsPercent = std::clamp(static_cast<float>(wpVar.getProperty("formantsPercent", 100.0)), 0.0f, 100.0f);
        c.warpParams.formantEnvelope = std::clamp(static_cast<float>(wpVar.getProperty("formantEnvelope", 128.0)), 0.0f, 256.0f);
        c.warpParams.transientSensitivity = std::clamp(static_cast<float>(wpVar.getProperty("transientSensitivity", 50.0)), 0.0f, 100.0f);
    }

    const auto wmVar = v.getProperty("warpMap", {});
    if (wmVar.isObject())
    {
        const double sr = std::clamp(static_cast<double>(wmVar.getProperty("sourceSampleRate", 48000.0)), 8000.0, 384000.0);
        const double nomBpm = std::clamp(static_cast<double>(wmVar.getProperty("nominalBpm", c.sourceBpm)), kMinProjectBpm, kMaxProjectBpm);
        const bool locked = static_cast<bool>(wmVar.getProperty("boundsLocked", false));
        std::vector<WarpMarker> markers;
        if (auto* mkArr = wmVar.getProperty("markers", {}).getArray())
        {
            for (const auto& item : *mkArr)
            {
                WarpMarker mk;
                mk.sourceSample = static_cast<int64_t>(static_cast<juce::int64>(item.getProperty("s", 0)));
                mk.beatPosition = static_cast<double>(item.getProperty("b", 0.0));
                mk.locked = static_cast<bool>(item.getProperty("lk", false));
                markers.push_back(mk);
            }
        }
        if (!markers.empty())
        {
            c.warpMap.setMarkers(markers, sr, nomBpm, false);
            c.warpMap.setBoundsLocked(locked, false);
        }
    }

    return c;
}

juce::var serializeDevice(const DeviceState& d)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty("id", d.id);
    obj->setProperty("name", d.name);
    obj->setProperty("type", static_cast<int>(d.type));
    obj->setProperty("bypassed", d.bypassed);
    obj->setProperty("presetIndex", d.presetIndex);
    obj->setProperty("pluginIdentifier", d.pluginIdentifier);
    if (d.vst3StateBase64.isNotEmpty())
        obj->setProperty("vst3StateBase64", d.vst3StateBase64);

    auto* pObj = new juce::DynamicObject();
    for (const auto& [k, val] : d.params)
        pObj->setProperty(k, val);
    obj->setProperty("params", juce::var(pObj));
    return juce::var(obj);
}

DeviceState deserializeDevice(const juce::var& v)
{
    const auto type = static_cast<DeviceType>(static_cast<int>(v.getProperty("type", 0)));
    DeviceState d = DeviceState::makeDefault(type);
    d.id = v.getProperty("id", d.id).toString();
    d.name = v.getProperty("name", d.name).toString();
    d.bypassed = static_cast<bool>(v.getProperty("bypassed", false));
    d.presetIndex = static_cast<int>(v.getProperty("presetIndex", 0));
    d.pluginIdentifier = v.getProperty("pluginIdentifier", "").toString();
    d.vst3StateBase64 = v.getProperty("vst3StateBase64", "").toString();

    if (auto* pObj = v.getProperty("params", {}).getDynamicObject())
    {
        for (const auto& prop : pObj->getProperties())
            d.params[prop.name.toString()] = static_cast<float>(prop.value);
    }
    return d;
}

} // namespace

juce::String ProjectSerializer::toJson(const Project& p, const juce::File& relativeBaseDir)
{
    auto* root = new juce::DynamicObject();
    root->setProperty("format", "sluga-project");
    root->setProperty("version", kProjectFormatVersion);
    root->setProperty("title", p.title);
    root->setProperty("author", p.author);
    root->setProperty("notes", p.notes);
    root->setProperty("sampleRate", p.sampleRate);
    root->setProperty("bitDepth", p.bitDepth);
    root->setProperty("bpm", p.bpm);
    root->setProperty("timeSigNum", p.timeSigNumerator);
    root->setProperty("timeSigDen", p.timeSigDenominator);
    root->setProperty("keyRoot", p.keyRoot);
    root->setProperty("keyScale", static_cast<int>(p.keyScale));
    root->setProperty("loopEnabled", p.loopEnabled);
    root->setProperty("loopStartBeat", p.loopStartBeat);
    root->setProperty("loopEndBeat", p.loopEndBeat);
    root->setProperty("metronomeEnabled", p.metronomeEnabled);
    root->setProperty("metronomeMode", static_cast<int>(p.metronomeMode));
    root->setProperty("metronomeGain", p.metronomeGain);
    root->setProperty("launchQuantize", static_cast<int>(p.launchQuantize));
    root->setProperty("masterVolumeDb", p.masterVolumeDb);
    root->setProperty("masterLimiterEnabled", p.masterLimiterEnabled);
    root->setProperty("dimSoloEnabled", p.dimSoloEnabled);
    root->setProperty("returnAVerbDb", p.returnAVerbDb);
    root->setProperty("returnBDelayDb", p.returnBDelayDb);

    juce::Array<juce::var> scenesArr;
    for (const auto& s : p.sceneNames)
        scenesArr.add(s);
    root->setProperty("sceneNames", scenesArr);

    juce::Array<juce::var> tempoArr;
    if (p.tempoMap.empty())
    {
        auto* t0 = new juce::DynamicObject();
        t0->setProperty("beat", 0.0);
        t0->setProperty("bpm", p.bpm);
        t0->setProperty("ramp", false);
        tempoArr.add(juce::var(t0));
    }
    else
    {
        for (const auto& te : p.tempoMap)
        {
            auto* tObj = new juce::DynamicObject();
            tObj->setProperty("beat", te.beat);
            tObj->setProperty("bpm", te.bpm);
            tObj->setProperty("ramp", te.linearRampToNext);
            tempoArr.add(juce::var(tObj));
        }
    }
    root->setProperty("tempoMap", tempoArr);

    juce::Array<juce::var> markersArr;
    for (const auto& m : p.markers)
    {
        auto* mObj = new juce::DynamicObject();
        mObj->setProperty("beat", m.beat);
        mObj->setProperty("name", m.name);
        mObj->setProperty("colour", m.colour.toString());
        markersArr.add(juce::var(mObj));
    }
    root->setProperty("markers", markersArr);

    juce::Array<juce::var> chordsArr;
    for (const auto& ch : p.chordTrack)
    {
        auto* cObj = new juce::DynamicObject();
        cObj->setProperty("startBeat", ch.startBeat);
        cObj->setProperty("lengthBeats", ch.lengthBeats);
        cObj->setProperty("symbol", ch.symbol);
        juce::Array<juce::var> notes;
        for (int n : ch.midiNotes)
            notes.add(n);
        cObj->setProperty("notes", notes);
        chordsArr.add(juce::var(cObj));
    }
    root->setProperty("chordTrack", chordsArr);

    juce::Array<juce::var> tracksArr;
    for (const auto& t : p.tracks)
    {
        auto* tObj = new juce::DynamicObject();
        tObj->setProperty("id", t.id);
        tObj->setProperty("name", t.name);
        tObj->setProperty("type", static_cast<int>(t.type));
        tObj->setProperty("colour", t.colour.toString());
        tObj->setProperty("inputBus", t.inputBus);
        tObj->setProperty("outputBus", t.outputBus);
        tObj->setProperty("volumeDb", t.volumeDb);
        tObj->setProperty("trimDb", t.trimDb);
        tObj->setProperty("pan", t.pan);
        tObj->setProperty("sendADb", t.sendADb);
        tObj->setProperty("sendBDb", t.sendBDb);
        tObj->setProperty("muted", t.muted);
        tObj->setProperty("soloed", t.soloed);
        tObj->setProperty("armed", t.armed);
        tObj->setProperty("monitorInput", t.monitorInput);
        tObj->setProperty("showAutomation", t.showAutomation);
        tObj->setProperty("tempoMode", static_cast<int>(t.tempoMode));
        tObj->setProperty("warpGroupId", t.warpGroupId);

        juce::Array<juce::var> devArr;
        for (const auto& d : t.devices)
            devArr.add(serializeDevice(d));
        tObj->setProperty("devices", devArr);

        juce::Array<juce::var> arrClips;
        for (const auto& c : t.arrangementClips)
            arrClips.add(serializeClip(c, relativeBaseDir));
        tObj->setProperty("arrangementClips", arrClips);

        juce::Array<juce::var> sessClips;
        for (int s = 0; s < kNumSessionScenes; ++s)
        {
            if (t.sessionClips[static_cast<size_t>(s)].has_value())
                sessClips.add(serializeClip(*t.sessionClips[static_cast<size_t>(s)], relativeBaseDir));
            else
                sessClips.add(juce::var());
        }
        tObj->setProperty("sessionClips", sessClips);

        auto* autoObj = new juce::DynamicObject();
        autoObj->setProperty("enabled", t.volumeAutomation.enabled);
        juce::Array<juce::var> pts;
        for (const auto& pt : t.volumeAutomation.points)
        {
            auto* pObj = new juce::DynamicObject();
            pObj->setProperty("b", pt.beat);
            pObj->setProperty("v", pt.value);
            pts.add(juce::var(pObj));
        }
        autoObj->setProperty("points", pts);
        tObj->setProperty("volumeAutomation", juce::var(autoObj));

        auto* patObj = new juce::DynamicObject();
        patObj->setProperty("swing", t.stepPattern.swing);
        patObj->setProperty("kitIndex", t.stepPattern.kitIndex);
        juce::Array<juce::var> rows;
        for (int r = 0; r < kNumDrumRows; ++r)
        {
            juce::Array<juce::var> row;
            for (int s = 0; s < kNumStepSeqSteps; ++s)
                row.add(t.stepPattern.steps[static_cast<size_t>(r)][static_cast<size_t>(s)]);
            rows.add(row);
        }
        patObj->setProperty("steps", rows);
        tObj->setProperty("stepPattern", juce::var(patObj));

        tracksArr.add(juce::var(tObj));
    }
    root->setProperty("tracks", tracksArr);

    return juce::JSON::toString(juce::var(root), false);
}

bool ProjectSerializer::fromJson(const juce::String& jsonText, Project& outProject, juce::String* errorMessage)
{
    if (jsonText.trim().isEmpty())
    {
        if (errorMessage) *errorMessage = "Datoteka projekta je prazna ili ostecena.";
        return false;
    }

    juce::var parsed;
    const auto res = juce::JSON::parse(jsonText, parsed);
    if (res.failed() || !parsed.isObject())
    {
        if (errorMessage)
            *errorMessage = "Datoteka projekta je ostecena (neispravan JSON): " + res.getErrorMessage();
        return false;
    }

    const auto fmt = parsed.getProperty("format", "").toString();
    if (fmt != "sluga-project")
    {
        if (errorMessage)
            *errorMessage = "Nepoznat format datoteke (ocekivan 'sluga-project', pronadjen '" + fmt + "').";
        return false;
    }

    const int version = static_cast<int>(parsed.getProperty("version", 0));
    if (version < 1 || version > kProjectFormatVersion)
    {
        if (errorMessage)
            *errorMessage = "Nepodrzana verzija projekta (" + juce::String(version)
                          + "). Ova verzija Sluga DAW podrzava verzije 1-" + juce::String(kProjectFormatVersion) + ".";
        return false;
    }

    Project p;
    p.formatVersion = version;
    p.title = parsed.getProperty("title", "Sluga Project").toString();
    p.author = parsed.getProperty("author", "").toString();
    p.notes = parsed.getProperty("notes", "").toString();
    p.sampleRate = std::clamp(static_cast<double>(parsed.getProperty("sampleRate", 48000.0)), 44100.0, 192000.0);
    p.bitDepth = static_cast<int>(parsed.getProperty("bitDepth", 24));
    if (p.bitDepth != 16 && p.bitDepth != 24 && p.bitDepth != 32)
        p.bitDepth = 24;

    p.bpm = std::clamp(static_cast<double>(parsed.getProperty("bpm", 120.0)), 20.0, 300.0);
    p.timeSigNumerator = std::clamp(static_cast<int>(parsed.getProperty("timeSigNum", 4)), 1, 16);
    p.timeSigDenominator = static_cast<int>(parsed.getProperty("timeSigDen", 4));
    if (p.timeSigDenominator != 2 && p.timeSigDenominator != 4 && p.timeSigDenominator != 8 && p.timeSigDenominator != 16)
        p.timeSigDenominator = 4;

    p.keyRoot = ((static_cast<int>(parsed.getProperty("keyRoot", 0)) % 12) + 12) % 12;
    p.keyScale = static_cast<ScaleType>(static_cast<int>(parsed.getProperty("keyScale", 1)));
    p.loopEnabled = static_cast<bool>(parsed.getProperty("loopEnabled", true));
    p.loopStartBeat = std::max(0.0, static_cast<double>(parsed.getProperty("loopStartBeat", 0.0)));
    p.loopEndBeat = std::max(p.loopStartBeat + 1.0, static_cast<double>(parsed.getProperty("loopEndBeat", 16.0)));
    p.metronomeEnabled = static_cast<bool>(parsed.getProperty("metronomeEnabled", false));
    p.metronomeMode = static_cast<MetronomeMode>(static_cast<int>(parsed.getProperty("metronomeMode", 1)));
    p.metronomeGain = static_cast<float>(parsed.getProperty("metronomeGain", 0.55));
    p.launchQuantize = static_cast<LaunchQuantize>(static_cast<int>(parsed.getProperty("launchQuantize", 2)));
    p.masterVolumeDb = static_cast<float>(parsed.getProperty("masterVolumeDb", -1.0));
    p.masterLimiterEnabled = static_cast<bool>(parsed.getProperty("masterLimiterEnabled", true));
    p.dimSoloEnabled = static_cast<bool>(parsed.getProperty("dimSoloEnabled", true));
    p.returnAVerbDb = static_cast<float>(parsed.getProperty("returnAVerbDb", -5.0));
    p.returnBDelayDb = static_cast<float>(parsed.getProperty("returnBDelayDb", -8.0));

    if (auto* scenesArr = parsed.getProperty("sceneNames", {}).getArray())
    {
        for (int i = 0; i < std::min(kNumSessionScenes, scenesArr->size()); ++i)
            p.sceneNames[static_cast<size_t>(i)] = (*scenesArr)[i].toString();
    }

    if (auto* tempoArr = parsed.getProperty("tempoMap", {}).getArray())
    {
        for (const auto& tv : *tempoArr)
        {
            p.tempoMap.push_back({
                std::max(0.0, static_cast<double>(tv.getProperty("beat", 0.0))),
                std::clamp(static_cast<double>(tv.getProperty("bpm", p.bpm)), 20.0, 300.0),
                static_cast<bool>(tv.getProperty("ramp", false))
            });
        }
    }
    if (p.tempoMap.empty())
        p.tempoMap.push_back({ 0.0, p.bpm, false });

    if (auto* markersArr = parsed.getProperty("markers", {}).getArray())
    {
        for (const auto& m : *markersArr)
        {
            p.markers.push_back({
                static_cast<double>(m.getProperty("beat", 0.0)),
                m.getProperty("name", "Marker").toString(),
                juce::Colour::fromString(m.getProperty("colour", "fff59e0b").toString())
            });
        }
    }

    if (auto* chordsArr = parsed.getProperty("chordTrack", {}).getArray())
    {
        for (const auto& ch : *chordsArr)
        {
            ChordEvent ev;
            ev.startBeat = static_cast<double>(ch.getProperty("startBeat", 0.0));
            ev.lengthBeats = static_cast<double>(ch.getProperty("lengthBeats", 4.0));
            ev.symbol = ch.getProperty("symbol", "Cm").toString();
            if (auto* nArr = ch.getProperty("notes", {}).getArray())
                for (const auto& nv : *nArr)
                    ev.midiNotes.push_back(static_cast<int>(nv));
            p.chordTrack.push_back(std::move(ev));
        }
    }

    if (auto* tracksArr = parsed.getProperty("tracks", {}).getArray())
    {
        for (const auto& tv : *tracksArr)
        {
            Track t;
            t.id = tv.getProperty("id", makeUniqueId("trk")).toString();
            t.name = tv.getProperty("name", "Track").toString();
            t.type = static_cast<TrackType>(static_cast<int>(tv.getProperty("type", 0)));
            t.colour = juce::Colour::fromString(tv.getProperty("colour", "ff38bdf8").toString());
            t.inputBus = tv.getProperty("inputBus", "In 1-2").toString();
            t.outputBus = tv.getProperty("outputBus", "Master").toString();
            t.volumeDb = static_cast<float>(tv.getProperty("volumeDb", 0.0));
            t.trimDb = static_cast<float>(tv.getProperty("trimDb", 0.0));
            t.pan = static_cast<float>(tv.getProperty("pan", 0.0));
            t.sendADb = static_cast<float>(tv.getProperty("sendADb", -24.0));
            t.sendBDb = static_cast<float>(tv.getProperty("sendBDb", -60.0));
            t.muted = static_cast<bool>(tv.getProperty("muted", false));
            t.soloed = static_cast<bool>(tv.getProperty("soloed", false));
            t.armed = static_cast<bool>(tv.getProperty("armed", false));
            t.monitorInput = static_cast<bool>(tv.getProperty("monitorInput", false));
            t.showAutomation = static_cast<bool>(tv.getProperty("showAutomation", false));
            t.tempoMode = static_cast<TrackTempoMode>(std::clamp(
                static_cast<int>(tv.getProperty("tempoMode", static_cast<int>(TrackTempoMode::Timestretch))), 0, 2));
            t.warpGroupId = std::max(0, static_cast<int>(tv.getProperty("warpGroupId", 0)));

            if (auto* devArr = tv.getProperty("devices", {}).getArray())
                for (const auto& dv : *devArr)
                    t.devices.push_back(deserializeDevice(dv));

            if (auto* arrClips = tv.getProperty("arrangementClips", {}).getArray())
                for (const auto& cv : *arrClips)
                    t.arrangementClips.push_back(deserializeClip(cv));

            if (auto* sessClips = tv.getProperty("sessionClips", {}).getArray())
            {
                for (int s = 0; s < std::min(kNumSessionScenes, sessClips->size()); ++s)
                    if ((*sessClips)[s].isObject())
                        t.sessionClips[static_cast<size_t>(s)] = deserializeClip((*sessClips)[s]);
            }

            const auto autoVar = tv.getProperty("volumeAutomation", {});
            if (autoVar.isObject())
            {
                t.volumeAutomation.enabled = static_cast<bool>(autoVar.getProperty("enabled", false));
                if (auto* pts = autoVar.getProperty("points", {}).getArray())
                {
                    for (const auto& pt : *pts)
                        t.volumeAutomation.points.push_back({
                            static_cast<double>(pt.getProperty("b", 0.0)),
                            static_cast<float>(pt.getProperty("v", 0.78))
                        });
                }
            }

            const auto patVar = tv.getProperty("stepPattern", {});
            if (patVar.isObject())
            {
                t.stepPattern.swing = static_cast<float>(patVar.getProperty("swing", 0.0));
                t.stepPattern.kitIndex = static_cast<int>(patVar.getProperty("kitIndex", 0));
                if (auto* rows = patVar.getProperty("steps", {}).getArray())
                {
                    for (int r = 0; r < std::min(kNumDrumRows, rows->size()); ++r)
                    {
                        if (auto* row = (*rows)[r].getArray())
                            for (int s = 0; s < std::min(kNumStepSeqSteps, row->size()); ++s)
                                t.stepPattern.steps[static_cast<size_t>(r)][static_cast<size_t>(s)] = static_cast<float>((*row)[s]);
                    }
                }
            }

            p.tracks.push_back(std::move(t));
        }
    }

    outProject = std::move(p);
    return true;
}

bool ProjectSerializer::saveToFile(const Project& project, const juce::File& file, juce::String* errorMessage)
{
    const auto json = toJson(project, file.getParentDirectory());
    juce::String err;
    if (!FileUtils::atomicWriteTextFile(file, json, err))
    {
        if (errorMessage) *errorMessage = err;
        return false;
    }
    return true;
}

bool ProjectSerializer::loadFromFile(const juce::File& file, Project& outProject, juce::String* errorMessage)
{
    if (!file.existsAsFile())
    {
        if (errorMessage)
            *errorMessage = "Datoteka projekta ne postoji: " + file.getFullPathName();
        return false;
    }
    if (!file.hasReadAccess())
    {
        if (errorMessage)
            *errorMessage = "Nema dozvole za citanje datoteke (ili je zakljucana): " + file.getFullPathName();
        return false;
    }

    juce::MemoryBlock bytes;
    if (!file.loadFileAsData(bytes))
    {
        if (errorMessage)
            *errorMessage = "Nije moguce ucitati datoteku (moguce zakljucana ili nedostupna): " + file.getFullPathName();
        return false;
    }

    const auto text = juce::String::fromUTF8(static_cast<const char*>(bytes.getData()), static_cast<int>(bytes.getSize()));
    if (!fromJson(text, outProject, errorMessage))
        return false;

    outProject.projectDirectory = file.getParentDirectory().getFullPathName();
    return true;
}

} // namespace sluga
