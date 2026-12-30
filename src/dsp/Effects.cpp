#include "dsp/Effects.h"

#include <algorithm>
#include <cmath>

namespace sluga
{

namespace
{
inline float dbToLin(float db) { return std::pow(10.0f, db / 20.0f); }
inline float linToDb(float lin) { return 20.0f * std::log10(std::max(1e-6f, lin)); }
} // namespace

// =============================================================================
// FenderAmpSim ("Twin & Tweed Amp")
// =============================================================================
juce::StringArray FenderAmpSim::getAmpModelNames()
{
    return { "Clean Twin '65", "Tweed Crunch '59", "British Drive", "Modern High-Gain", "Rumble Bass" };
}

juce::StringArray FenderAmpSim::getCabModelNames()
{
    return { "1x12 Open Back", "2x12 Twin Jensen", "4x12 Closed Studio", "1x15 Rumble Bass" };
}

void FenderAmpSim::prepare(double sr, int maxBlockSize)
{
    sampleRate = std::max(8000.0, sr);
    juce::dsp::ProcessSpec spec { sampleRate, static_cast<juce::uint32>(std::max(64, maxBlockSize)), 2 };
    springReverb.prepare(spec);
    wetScratch.setSize(2, std::max(64, maxBlockSize));
    reset();
}

void FenderAmpSim::reset()
{
    bassFilterL.reset(); bassFilterR.reset();
    midFilterL.reset(); midFilterR.reset();
    trebleFilterL.reset(); trebleFilterR.reset();
    cabHpL.reset(); cabHpR.reset();
    cabLpL.reset(); cabLpR.reset();
    cabResL.reset(); cabResR.reset();
    springReverb.reset();
    lastCab = -1;
    lastBass = lastMid = lastTreble = lastPresence = -999.0f;
}

void FenderAmpSim::process(juce::AudioBuffer<float>& buffer, const DeviceState& state, bool ignoreBypass)
{
    if (!ignoreBypass && state.bypassed)
        return;

    const int numSamples = buffer.getNumSamples();
    const int numCh = buffer.getNumChannels();
    if (numSamples <= 0 || numCh <= 0)
        return;

    const int model = std::clamp(static_cast<int>(std::round(state.getParam("model", 0.0f))), 0, 4);
    const float gainKnob = std::clamp(state.getParam("gain", 0.38f), 0.0f, 1.0f);
    const float bass = std::clamp(state.getParam("bass", 0.55f), 0.0f, 1.0f);
    const float mid = std::clamp(state.getParam("mid", 0.52f), 0.0f, 1.0f);
    const float treble = std::clamp(state.getParam("treble", 0.62f), 0.0f, 1.0f);
    const float presence = std::clamp(state.getParam("presence", 0.45f), 0.0f, 1.0f);
    const float springMix = std::clamp(state.getParam("springVerb", 0.22f), 0.0f, 1.0f);
    const int cabModel = std::clamp(static_cast<int>(std::round(state.getParam("cabModel", 1.0f))), 0, 3);
    const float master = std::clamp(state.getParam("master", 0.68f), 0.0f, 1.2f);

    if (std::abs(bass - lastBass) > 1e-3f || std::abs(mid - lastMid) > 1e-3f
        || std::abs(treble - lastTreble) > 1e-3f || std::abs(presence - lastPresence) > 1e-3f)
    {
        lastBass = bass; lastMid = mid; lastTreble = treble; lastPresence = presence;
        const float bassDb = (bass - 0.5f) * 14.0f;
        const float midDb = (mid - 0.5f) * 12.0f;
        const float trebleDb = (treble - 0.5f) * 14.0f + (presence - 0.5f) * 5.0f;

        auto cBass = juce::dsp::IIR::Coefficients<float>::makeLowShelf(sampleRate, 130.0f, 0.7f, dbToLin(bassDb));
        auto cMid  = juce::dsp::IIR::Coefficients<float>::makePeakFilter(sampleRate, 680.0f, 1.1f, dbToLin(midDb));
        auto cTreb = juce::dsp::IIR::Coefficients<float>::makeHighShelf(sampleRate, 2900.0f, 0.75f, dbToLin(trebleDb));

        *bassFilterL.coefficients = *cBass; *bassFilterR.coefficients = *cBass;
        *midFilterL.coefficients = *cMid;   *midFilterR.coefficients = *cMid;
        *trebleFilterL.coefficients = *cTreb; *trebleFilterR.coefficients = *cTreb;
    }

    if (cabModel != lastCab)
    {
        lastCab = cabModel;
        float hpF = 80.0f, lpF = 5400.0f, resF = 180.0f, resGainDb = 2.5f;
        switch (cabModel)
        {
            case 0: hpF = 95.0f; lpF = 5600.0f; resF = 210.0f; resGainDb = 2.2f; break; // 1x12
            case 1: hpF = 80.0f; lpF = 6200.0f; resF = 165.0f; resGainDb = 2.8f; break; // 2x12 Twin
            case 2: hpF = 85.0f; lpF = 4700.0f; resF = 135.0f; resGainDb = 3.5f; break; // 4x12 Closed
            case 3: hpF = 38.0f; lpF = 3400.0f; resF = 92.0f;  resGainDb = 4.0f; break; // 1x15 Bass
        }
        auto cHp = juce::dsp::IIR::Coefficients<float>::makeHighPass(sampleRate, hpF, 0.72f);
        auto cLp = juce::dsp::IIR::Coefficients<float>::makeLowPass(sampleRate, std::min(lpF, static_cast<float>(sampleRate * 0.44)), 0.78f);
        auto cRes = juce::dsp::IIR::Coefficients<float>::makePeakFilter(sampleRate, resF, 1.4f, dbToLin(resGainDb));
        *cabHpL.coefficients = *cHp; *cabHpR.coefficients = *cHp;
        *cabLpL.coefficients = *cLp; *cabLpR.coefficients = *cLp;
        *cabResL.coefficients = *cRes; *cabResR.coefficients = *cRes;
    }

    // Amp model preamp drive curve parameters
    static constexpr float kDriveScale[5] = { 2.2f, 5.5f, 9.5f, 16.0f, 3.2f };
    static constexpr float kAsymBias[5]   = { 0.06f, 0.14f, 0.18f, 0.24f, 0.08f };
    const float drive = 1.0f + gainKnob * kDriveScale[model];
    const float asym = kAsymBias[model];
    const float normOut = (1.0f / std::tanh(drive * 0.65f + 0.35f)) * master * 0.82f;

    float* chL = buffer.getWritePointer(0);
    float* chR = numCh > 1 ? buffer.getWritePointer(1) : chL;

    auto shapeTube = [&](float x) -> float {
        float driven = x * drive + asym * (x * x);
        float sat = std::tanh(driven) - std::tanh(asym * 0.05f);
        // Second subtle power-tube stage for Tweed/British/High-Gain
        if (model >= 1 && model <= 3)
            sat = std::tanh(sat * (1.25f + gainKnob * 0.9f));
        return sat * normOut;
    };

    for (int s = 0; s < numSamples; ++s)
    {
        float l = shapeTube(chL[s]);
        l = bassFilterL.processSample(l);
        l = midFilterL.processSample(l);
        l = trebleFilterL.processSample(l);
        l = cabHpL.processSample(l);
        l = cabResL.processSample(l);
        l = cabLpL.processSample(l);
        chL[s] = l;

        if (numCh > 1)
        {
            float r = shapeTube(chR[s]);
            r = bassFilterR.processSample(r);
            r = midFilterR.processSample(r);
            r = trebleFilterR.processSample(r);
            r = cabHpR.processSample(r);
            r = cabResR.processSample(r);
            r = cabLpR.processSample(r);
            chR[s] = r;
        }
    }

    // Classic Fender Spring Reverb tank
    if (springMix > 0.005f)
    {
        if (wetScratch.getNumSamples() < numSamples)
            wetScratch.setSize(2, numSamples, false, false, true);

        wetScratch.copyFrom(0, 0, chL, numSamples);
        wetScratch.copyFrom(1, 0, numCh > 1 ? chR : chL, numSamples);

        juce::dsp::Reverb::Parameters rp;
        rp.roomSize = 0.42f + springMix * 0.25f;
        rp.damping = 0.35f;
        rp.wetLevel = 1.0f;
        rp.dryLevel = 0.0f;
        rp.width = 0.55f;
        springReverb.setParameters(rp);

        juce::dsp::AudioBlock<float> block(wetScratch.getArrayOfWritePointers(), 2, static_cast<size_t>(numSamples));
        juce::dsp::ProcessContextReplacing<float> ctx(block);
        springReverb.process(ctx);

        const float wetG = springMix * 0.45f;
        for (int s = 0; s < numSamples; ++s)
        {
            chL[s] += wetScratch.getSample(0, s) * wetG;
            if (numCh > 1)
                chR[s] += wetScratch.getSample(1, s) * wetG;
        }
    }
}

// =============================================================================
// ParametricEQ (4-Band)
// =============================================================================
void ParametricEQ::prepare(double sr, int /*maxBlockSize*/)
{
    sampleRate = std::max(8000.0, sr);
    reset();
}

void ParametricEQ::reset()
{
    for (auto& f : filtersL) f.reset();
    for (auto& f : filtersR) f.reset();
}

void ParametricEQ::process(juce::AudioBuffer<float>& buffer, const DeviceState& state, bool ignoreBypass)
{
    if (!ignoreBypass && state.bypassed)
        return;

    const int numSamples = buffer.getNumSamples();
    const int numCh = buffer.getNumChannels();
    if (numSamples <= 0 || numCh <= 0)
        return;

    const float lowF  = std::clamp(state.getParam("lowFreq", 95.0f), 30.0f, 400.0f);
    const float lowG  = std::clamp(state.getParam("lowGain", 0.0f), -15.0f, 15.0f);
    const float lmF   = std::clamp(state.getParam("lmFreq", 360.0f), 120.0f, 2000.0f);
    const float lmG   = std::clamp(state.getParam("lmGain", 0.0f), -15.0f, 15.0f);
    const float lmQ   = std::clamp(state.getParam("lmQ", 1.0f), 0.4f, 6.0f);
    const float hmF   = std::clamp(state.getParam("hmFreq", 2400.0f), 500.0f, 8000.0f);
    const float hmG   = std::clamp(state.getParam("hmGain", 0.0f), -15.0f, 15.0f);
    const float hmQ   = std::clamp(state.getParam("hmQ", 1.0f), 0.4f, 6.0f);
    const float highF = std::clamp(state.getParam("highFreq", 8500.0f), 2500.0f, 16000.0f);
    const float highG = std::clamp(state.getParam("highGain", 0.0f), -15.0f, 15.0f);

    if (std::abs(lowG) < 0.02f && std::abs(lmG) < 0.02f && std::abs(hmG) < 0.02f && std::abs(highG) < 0.02f)
        return;

    auto c0 = juce::dsp::IIR::Coefficients<float>::makeLowShelf(sampleRate, lowF, 0.707f, dbToLin(lowG));
    auto c1 = juce::dsp::IIR::Coefficients<float>::makePeakFilter(sampleRate, lmF, lmQ, dbToLin(lmG));
    auto c2 = juce::dsp::IIR::Coefficients<float>::makePeakFilter(sampleRate, hmF, hmQ, dbToLin(hmG));
    auto c3 = juce::dsp::IIR::Coefficients<float>::makeHighShelf(sampleRate, std::min(highF, static_cast<float>(sampleRate * 0.45)), 0.707f, dbToLin(highG));

    *filtersL[0].coefficients = *c0; *filtersR[0].coefficients = *c0;
    *filtersL[1].coefficients = *c1; *filtersR[1].coefficients = *c1;
    *filtersL[2].coefficients = *c2; *filtersR[2].coefficients = *c2;
    *filtersL[3].coefficients = *c3; *filtersR[3].coefficients = *c3;

    float* chL = buffer.getWritePointer(0);
    float* chR = numCh > 1 ? buffer.getWritePointer(1) : chL;

    for (int s = 0; s < numSamples; ++s)
    {
        float l = chL[s];
        for (int b = 0; b < 4; ++b)
            l = filtersL[static_cast<size_t>(b)].processSample(l);
        chL[s] = l;

        if (numCh > 1)
        {
            float r = chR[s];
            for (int b = 0; b < 4; ++b)
                r = filtersR[static_cast<size_t>(b)].processSample(r);
            chR[s] = r;
        }
    }
}

float ParametricEQ::computeMagnitudeDb(const DeviceState& state, double freqHz, double sr)
{
    const double safeSr = std::max(8000.0, sr);
    const float lowF  = std::clamp(state.getParam("lowFreq", 95.0f), 30.0f, 400.0f);
    const float lowG  = std::clamp(state.getParam("lowGain", 0.0f), -15.0f, 15.0f);
    const float lmF   = std::clamp(state.getParam("lmFreq", 360.0f), 120.0f, 2000.0f);
    const float lmG   = std::clamp(state.getParam("lmGain", 0.0f), -15.0f, 15.0f);
    const float lmQ   = std::clamp(state.getParam("lmQ", 1.0f), 0.4f, 6.0f);
    const float hmF   = std::clamp(state.getParam("hmFreq", 2400.0f), 500.0f, 8000.0f);
    const float hmG   = std::clamp(state.getParam("hmGain", 0.0f), -15.0f, 15.0f);
    const float hmQ   = std::clamp(state.getParam("hmQ", 1.0f), 0.4f, 6.0f);
    const float highF = std::clamp(state.getParam("highFreq", 8500.0f), 2500.0f, 16000.0f);
    const float highG = std::clamp(state.getParam("highGain", 0.0f), -15.0f, 15.0f);

    auto c0 = juce::dsp::IIR::Coefficients<float>::makeLowShelf(safeSr, lowF, 0.707f, dbToLin(lowG));
    auto c1 = juce::dsp::IIR::Coefficients<float>::makePeakFilter(safeSr, lmF, lmQ, dbToLin(lmG));
    auto c2 = juce::dsp::IIR::Coefficients<float>::makePeakFilter(safeSr, hmF, hmQ, dbToLin(hmG));
    auto c3 = juce::dsp::IIR::Coefficients<float>::makeHighShelf(safeSr, std::min(highF, static_cast<float>(safeSr * 0.45)), 0.707f, dbToLin(highG));

    const double mag = c0->getMagnitudeForFrequency(freqHz, safeSr)
                     * c1->getMagnitudeForFrequency(freqHz, safeSr)
                     * c2->getMagnitudeForFrequency(freqHz, safeSr)
                     * c3->getMagnitudeForFrequency(freqHz, safeSr);
    return linToDb(static_cast<float>(mag));
}

// =============================================================================
// StudioCompressor
// =============================================================================
void StudioCompressor::prepare(double sr, int /*maxBlockSize*/)
{
    sampleRate = std::max(8000.0, sr);
    reset();
}

void StudioCompressor::reset()
{
    envelope = 0.0f;
    gainReductionDb.store(0.0f, std::memory_order_relaxed);
}

void StudioCompressor::process(juce::AudioBuffer<float>& buffer, const DeviceState& state, bool ignoreBypass)
{
    if (!ignoreBypass && state.bypassed)
    {
        gainReductionDb.store(0.0f, std::memory_order_relaxed);
        return;
    }

    const int numSamples = buffer.getNumSamples();
    const int numCh = buffer.getNumChannels();
    if (numSamples <= 0 || numCh <= 0)
        return;

    const float threshDb = std::clamp(state.getParam("threshold", -16.0f), -48.0f, 0.0f);
    const float ratio = std::clamp(state.getParam("ratio", 3.5f), 1.0f, 20.0f);
    const float attackMs = std::clamp(state.getParam("attackMs", 12.0f), 0.5f, 150.0f);
    const float releaseMs = std::clamp(state.getParam("releaseMs", 120.0f), 15.0f, 800.0f);
    const float makeupLin = dbToLin(std::clamp(state.getParam("makeupDb", 2.0f), -6.0f, 18.0f));
    const float mix = std::clamp(state.getParam("mix", 1.0f), 0.0f, 1.0f);

    const float attCoeff = std::exp(-1.0f / static_cast<float>(attackMs * 0.001 * sampleRate));
    const float relCoeff = std::exp(-1.0f / static_cast<float>(releaseMs * 0.001 * sampleRate));
    constexpr float kneeDb = 6.0f;

    float* chL = buffer.getWritePointer(0);
    float* chR = numCh > 1 ? buffer.getWritePointer(1) : chL;
    float maxGr = 0.0f;

    for (int s = 0; s < numSamples; ++s)
    {
        const float dryL = chL[s];
        const float dryR = numCh > 1 ? chR[s] : dryL;
        const float det = std::max(std::abs(dryL), std::abs(dryR));

        if (det > envelope)
            envelope = attCoeff * envelope + (1.0f - attCoeff) * det;
        else
            envelope = relCoeff * envelope + (1.0f - relCoeff) * det;

        const float envDb = linToDb(envelope);
        float grDb = 0.0f;
        const float over = envDb - threshDb;
        if (over > kneeDb * 0.5f)
        {
            grDb = over * (1.0f - 1.0f / ratio);
        }
        else if (over > -kneeDb * 0.5f)
        {
            const float x = over + kneeDb * 0.5f;
            grDb = (1.0f - 1.0f / ratio) * (x * x) / (2.0f * kneeDb);
        }

        maxGr = std::max(maxGr, grDb);
        const float gain = dbToLin(-grDb) * makeupLin;
        chL[s] = dryL * (1.0f - mix) + (dryL * gain) * mix;
        if (numCh > 1)
            chR[s] = dryR * (1.0f - mix) + (dryR * gain) * mix;
    }

    gainReductionDb.store(maxGr, std::memory_order_relaxed);
}

// =============================================================================
// StudioVerb
// =============================================================================
void StudioVerb::prepare(double sr, int maxBlockSize)
{
    sampleRate = std::max(8000.0, sr);
    juce::dsp::ProcessSpec spec { sampleRate, static_cast<juce::uint32>(std::max(64, maxBlockSize)), 2 };
    reverb.prepare(spec);
    auto hp = juce::dsp::IIR::Coefficients<float>::makeHighPass(sampleRate, 110.0f, 0.707f);
    *lowCutL.coefficients = *hp;
    *lowCutR.coefficients = *hp;
    reset();
}

void StudioVerb::reset()
{
    reverb.reset();
    lowCutL.reset();
    lowCutR.reset();
}

void StudioVerb::process(juce::AudioBuffer<float>& buffer, const DeviceState& state, bool ignoreBypass)
{
    if ((!ignoreBypass && state.bypassed) || buffer.getNumSamples() <= 0)
        return;

    const float size = std::clamp(state.getParam("size", 0.62f), 0.05f, 0.98f);
    const float damping = std::clamp(state.getParam("damping", 0.45f), 0.0f, 1.0f);
    const float width = std::clamp(state.getParam("width", 0.85f), 0.0f, 1.0f);
    const float mix = std::clamp(state.getParam("mix", 0.24f), 0.0f, 1.0f);

    juce::dsp::Reverb::Parameters rp;
    rp.roomSize = size;
    rp.damping = damping;
    rp.width = width;
    rp.wetLevel = mix * 0.85f;
    rp.dryLevel = 1.0f - mix * 0.45f;
    reverb.setParameters(rp);

    juce::dsp::AudioBlock<float> block(buffer);
    juce::dsp::ProcessContextReplacing<float> ctx(block);
    reverb.process(ctx);
}

// =============================================================================
// StereoDelay
// =============================================================================
juce::StringArray StereoDelay::getDivisionNames()
{
    return { "1/16", "1/8", "1/8 Dotted", "1/4", "1/2" };
}

void StereoDelay::prepare(double sr, int /*maxBlockSize*/)
{
    sampleRate = std::max(8000.0, sr);
    const size_t maxSamples = static_cast<size_t>(sampleRate * 2.5) + 16;
    bufL.assign(maxSamples, 0.0f);
    bufR.assign(maxSamples, 0.0f);
    reset();
}

void StereoDelay::reset()
{
    std::fill(bufL.begin(), bufL.end(), 0.0f);
    std::fill(bufR.begin(), bufR.end(), 0.0f);
    writePos = 0;
    lpL = lpR = 0.0f;
}

void StereoDelay::process(juce::AudioBuffer<float>& buffer, const DeviceState& state, double bpm, bool ignoreBypass)
{
    if ((!ignoreBypass && state.bypassed) || bufL.empty() || buffer.getNumSamples() <= 0)
        return;

    static constexpr double kDivBeats[5] = { 0.25, 0.5, 0.75, 1.0, 2.0 };
    const int divL = std::clamp(static_cast<int>(std::round(state.getParam("divL", 2.0f))), 0, 4);
    const int divR = std::clamp(static_cast<int>(std::round(state.getParam("divR", 3.0f))), 0, 4);
    const float fb = std::clamp(state.getParam("feedback", 0.36f), 0.0f, 0.88f);
    const float toneHz = std::clamp(state.getParam("tone", 4200.0f), 400.0f, 16000.0f);
    const float mix = std::clamp(state.getParam("mix", 0.22f), 0.0f, 1.0f);

    const double secPerBeat = 60.0 / std::clamp(bpm, 40.0, 260.0);
    const int maxLen = static_cast<int>(bufL.size());
    const int delaySampL = std::clamp(static_cast<int>(kDivBeats[divL] * secPerBeat * sampleRate), 16, maxLen - 4);
    const int delaySampR = std::clamp(static_cast<int>(kDivBeats[divR] * secPerBeat * sampleRate), 16, maxLen - 4);

    const float lpAlpha = std::clamp(1.0f - std::exp(-2.0f * 3.14159265f * toneHz / static_cast<float>(sampleRate)), 0.02f, 0.99f);

    const int numSamples = buffer.getNumSamples();
    const int numCh = buffer.getNumChannels();
    float* chL = buffer.getWritePointer(0);
    float* chR = numCh > 1 ? buffer.getWritePointer(1) : chL;

    for (int s = 0; s < numSamples; ++s)
    {
        const int readL = (writePos - delaySampL + maxLen) % maxLen;
        const int readR = (writePos - delaySampR + maxLen) % maxLen;

        const float dL = bufL[static_cast<size_t>(readL)];
        const float dR = bufR[static_cast<size_t>(readR)];

        lpL += lpAlpha * (dL - lpL);
        lpR += lpAlpha * (dR - lpR);

        const float inL = chL[s];
        const float inR = numCh > 1 ? chR[s] : inL;

        // Cross-fed ping-pong sheen
        bufL[static_cast<size_t>(writePos)] = inL + lpR * fb;
        bufR[static_cast<size_t>(writePos)] = inR + lpL * fb;

        chL[s] = inL * (1.0f - mix * 0.4f) + lpL * mix;
        if (numCh > 1)
            chR[s] = inR * (1.0f - mix * 0.4f) + lpR * mix;

        writePos = (writePos + 1) % maxLen;
    }
}

// =============================================================================
// MasterLimiter
// =============================================================================
void MasterLimiter::prepare(double sr, int /*maxBlockSize*/)
{
    sampleRate = std::max(8000.0, sr);
    reset();
}

void MasterLimiter::reset()
{
    envGain = 1.0f;
    gainReductionDb.store(0.0f, std::memory_order_relaxed);
}

void MasterLimiter::process(juce::AudioBuffer<float>& buffer, bool enabled)
{
    if (!enabled)
    {
        gainReductionDb.store(0.0f, std::memory_order_relaxed);
        return;
    }

    const int numSamples = buffer.getNumSamples();
    const int numCh = buffer.getNumChannels();
    if (numSamples <= 0 || numCh <= 0)
        return;

    const float ceiling = dbToLin(-0.3f); // ~0.966
    const float relCoeff = std::exp(-1.0f / static_cast<float>(0.08 * sampleRate));

    float* chL = buffer.getWritePointer(0);
    float* chR = numCh > 1 ? buffer.getWritePointer(1) : chL;
    float minGain = 1.0f;

    for (int s = 0; s < numSamples; ++s)
    {
        const float peak = std::max(std::abs(chL[s]), std::abs(chR[s]));
        const float targetGain = (peak > ceiling) ? (ceiling / peak) : 1.0f;

        if (targetGain < envGain)
            envGain = targetGain; // Instant attack brickwall catch
        else
            envGain = relCoeff * envGain + (1.0f - relCoeff) * targetGain;

        minGain = std::min(minGain, envGain);
        chL[s] = std::clamp(chL[s] * envGain, -ceiling, ceiling);
        if (numCh > 1)
            chR[s] = std::clamp(chR[s] * envGain, -ceiling, ceiling);
    }

    gainReductionDb.store(std::max(0.0f, -linToDb(minGain)), std::memory_order_relaxed);
}

// =============================================================================
// LatencyDelayProcessor (transparent fixed integer sample delay for PDC)
// =============================================================================
void LatencyDelayProcessor::prepare(double /*sr*/, int /*maxBlockSize*/)
{
    ringL.assign(static_cast<size_t>(kRingSize), 0.0f);
    ringR.assign(static_cast<size_t>(kRingSize), 0.0f);
    writeIdx = 0;
}

void LatencyDelayProcessor::reset() noexcept
{
    std::fill(ringL.begin(), ringL.end(), 0.0f);
    std::fill(ringR.begin(), ringR.end(), 0.0f);
    writeIdx = 0;
}

void LatencyDelayProcessor::process(juce::AudioBuffer<float>& buffer, int latencySamples) noexcept
{
    const int d = std::clamp(latencySamples, 0, kMaxLatencySamples);
    if (d <= 0 || ringL.empty())
        return;

    const int numSamples = buffer.getNumSamples();
    const int numCh = buffer.getNumChannels();
    if (numSamples <= 0 || numCh <= 0)
        return;

    float* chL = buffer.getWritePointer(0);
    float* chR = numCh > 1 ? buffer.getWritePointer(1) : nullptr;
    float* rL = ringL.data();
    float* rR = ringR.data();

    for (int s = 0; s < numSamples; ++s)
    {
        const int rIdx = (writeIdx - d) & kRingMask;
        const float inL = chL[s];
        rL[writeIdx] = inL;
        chL[s] = rL[rIdx];

        if (chR != nullptr)
        {
            const float inR = chR[s];
            rR[writeIdx] = inR;
            chR[s] = rR[rIdx];
        }
        writeIdx = (writeIdx + 1) & kRingMask;
    }
}

// =============================================================================
// BusMixFxProcessor (Console Tube, Tape Warmth, Analog Bus)
// =============================================================================
void BusMixFxProcessor::prepare(double sr, int /*maxBlockSize*/)
{
    sampleRate = std::max(8000.0, sr);
    reset();
}

void BusMixFxProcessor::reset() noexcept
{
    lpL = lpR = 0.0f;
    dcL = dcR = 0.0f;
}

void BusMixFxProcessor::process(juce::AudioBuffer<float>& buffer, BusMixFxType type, float drive) noexcept
{
    if (type == BusMixFxType::None)
        return;

    const int numSamples = buffer.getNumSamples();
    const int numCh = buffer.getNumChannels();
    if (numSamples <= 0 || numCh <= 0)
        return;

    const float drv = std::clamp(drive, 0.0f, 1.0f);
    if (drv <= 0.001f)
        return;

    float* chL = buffer.getWritePointer(0);
    float* chR = numCh > 1 ? buffer.getWritePointer(1) : nullptr;

    const float lpAlpha = (type == BusMixFxType::TapeWarmth)
        ? std::clamp(1.0f - std::exp(-2.0f * 3.14159265f * (12500.0f - drv * 3500.0f) / static_cast<float>(sampleRate)), 0.05f, 0.99f)
        : 0.95f;
    const float dcAlpha = 1.0f - std::exp(-2.0f * 3.14159265f * 15.0f / static_cast<float>(sampleRate));

    auto shapeSample = [&](float x, float& lp, float& dc) -> float {
        float y = x;
        switch (type)
        {
            case BusMixFxType::ConsoleTube:
            {
                const float g = 1.0f + drv * 1.4f;
                const float asym = 0.04f * drv;
                y = std::tanh(x * g + asym * x * x) / g;
                dc += dcAlpha * (y - dc);
                y -= dc;
                break;
            }
            case BusMixFxType::TapeWarmth:
            {
                const float g = 1.0f + drv * 1.8f;
                const float sat = std::tanh(x * g) / std::tanh(g);
                lp += lpAlpha * (sat - lp);
                y = sat * (1.0f - 0.35f * drv) + lp * (0.35f * drv);
                break;
            }
            case BusMixFxType::AnalogBus:
            {
                const float g = 1.0f + drv * 0.9f;
                const float sat = (x * g) / (1.0f + 0.35f * drv * std::abs(x * g));
                y = sat / g;
                break;
            }
            case BusMixFxType::None:
                break;
        }
        return y;
    };

    for (int s = 0; s < numSamples; ++s)
    {
        chL[s] = shapeSample(chL[s], lpL, dcL);
        if (chR != nullptr)
            chR[s] = shapeSample(chR[s], lpR, dcR);
    }
}

} // namespace sluga
