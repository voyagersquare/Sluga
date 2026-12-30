#include "warp/IStretchEngine.h"
#include "warp/BeatsEngine.h"
#include "warp/RePitchEngine.h"
#include "warp/SpectralEngine.h"
#include "warp/TextureEngine.h"
#include "warp/TonesEngine.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace sluga
{

int IStretchEngine::getRequiredInputSamples(int desiredOutputSamples) const noexcept
{
    return std::max(0, desiredOutputSamples);
}

OfflineStretchResult renderOfflineStretch(IStretchEngine& engine,
                                          const juce::AudioBuffer<float>& input,
                                          double sampleRate,
                                          double timeRatio,
                                          double pitchSemitones,
                                          float formantPercent,
                                          float formantEnvelope,
                                          StretchQualityMode quality,
                                          int chunkSize)
{
    OfflineStretchResult result;
    const int numChannels = std::clamp(input.getNumChannels(), 1, 2);
    const int numInputSamples = input.getNumSamples();
    const double clampedRatio = std::clamp(timeRatio, kMinStretchTimeRatio, kMaxStretchTimeRatio);
    const int safeChunk = std::clamp(chunkSize, 32, 4096);

    result.expectedSamples = static_cast<int64_t>(std::llround(static_cast<double>(numInputSamples) * clampedRatio));
    if (numInputSamples <= 0 || result.expectedSamples <= 0)
    {
        result.buffer.setSize(numChannels, 0);
        result.actualSamples = 0;
        result.bypassed = true;
        return result;
    }

    engine.prepare(sampleRate, safeChunk, numChannels, quality);
    engine.reset();
    engine.setTimeRatio(clampedRatio);
    engine.setPitchSemitones(pitchSemitones);
    engine.setFormant(formantPercent, formantEnvelope);
    result.bypassed = engine.isBypassActive();

    const int capacitySamples = static_cast<int>(result.expectedSamples) + safeChunk * 4 + engine.getLatency() + 64;
    juce::AudioBuffer<float> rawOut(numChannels, capacitySamples);
    rawOut.clear();

    std::vector<const float*> inPtrs(static_cast<size_t>(numChannels));
    std::vector<float*> outPtrs(static_cast<size_t>(numChannels));

    int inputOffset = 0;
    int outputOffset = 0;

    // 1. Feed all source samples in bounded chunks
    while (inputOffset < numInputSamples)
    {
        const int inChunk = std::min(safeChunk, numInputSamples - inputOffset);
        const int outRoom = capacitySamples - outputOffset;
        if (outRoom <= 0)
            break;

        const int outAsk = std::min(safeChunk * 4, outRoom);
        for (int ch = 0; ch < numChannels; ++ch)
        {
            inPtrs[static_cast<size_t>(ch)] = input.getReadPointer(ch) + inputOffset;
            outPtrs[static_cast<size_t>(ch)] = rawOut.getWritePointer(ch) + outputOffset;
        }

        int consumed = 0;
        const int produced = engine.process(inPtrs.data(), inChunk, outPtrs.data(), outAsk, &consumed);
        inputOffset += consumed;
        outputOffset += produced;

        if (consumed == 0 && produced == 0)
            break;
    }

    // 2. Drain remaining buffered frames via flush()
    for (int guard = 0; guard < 1024 && outputOffset < capacitySamples; ++guard)
    {
        const int outAsk = std::min(safeChunk * 4, capacitySamples - outputOffset);
        for (int ch = 0; ch < numChannels; ++ch)
            outPtrs[static_cast<size_t>(ch)] = rawOut.getWritePointer(ch) + outputOffset;

        const int produced = engine.flush(outPtrs.data(), outAsk);
        outputOffset += produced;
        if (produced == 0)
            break;
    }

    result.actualSamples = static_cast<int64_t>(outputOffset);
    result.buffer.setSize(numChannels, outputOffset, false, false, false);
    for (int ch = 0; ch < numChannels; ++ch)
        result.buffer.copyFrom(ch, 0, rawOut, ch, 0, outputOffset);

    return result;
}

std::unique_ptr<IStretchEngine> createStretchEngine(WarpMode mode)
{
    switch (mode)
    {
        case WarpMode::Beats:
            return std::make_unique<BeatsEngine>();
        case WarpMode::Tones:
            return std::make_unique<TonesEngine>();
        case WarpMode::Texture:
            return std::make_unique<TextureEngine>();
        case WarpMode::RePitch:
            return std::make_unique<RePitchEngine>();
        case WarpMode::Complex:
            return std::make_unique<SpectralEngine>(false);
        case WarpMode::ComplexPro:
            return std::make_unique<SpectralEngine>(true);
        case WarpMode::Auto:
        default:
            return std::make_unique<SpectralEngine>(false);
    }
}

void applyWarpParameters(IStretchEngine& engine,
                         const WarpParameters& params,
                         double sourceTempoBpm) noexcept
{
    engine.setPitchSemitones(params.getTotalPitchSemitones());
    engine.setFormant(params.formantsPercent, params.formantEnvelope);

    switch (engine.getMode())
    {
        case WarpMode::Beats:
        {
            auto& beats = static_cast<BeatsEngine&>(engine);
            beats.setBeatsParameters(params.beatsPreserve, params.beatsLoopMode, params.beatsEnvelope);
            beats.setSourceTempoBpm(sourceTempoBpm);
            break;
        }
        case WarpMode::Tones:
        {
            auto& tones = static_cast<TonesEngine&>(engine);
            tones.setGrainSizeMs(params.tonesGrainSizeMs);
            break;
        }
        case WarpMode::Texture:
        {
            auto& texture = static_cast<TextureEngine&>(engine);
            texture.setTextureParameters(params.textureGrainSizeMs, params.textureFluctuation);
            break;
        }
        case WarpMode::RePitch:
        case WarpMode::Complex:
        case WarpMode::ComplexPro:
        case WarpMode::Auto:
        default:
            break;
    }
}

std::unique_ptr<IStretchEngine> createStretchEngineForParams(const WarpParameters& params,
                                                             double sourceTempoBpm)
{
    auto engine = createStretchEngine(params.getEffectiveMode());
    if (engine)
        applyWarpParameters(*engine, params, sourceTempoBpm);
    return engine;
}

} // namespace sluga
