// SpdifEncoder.cpp  — see SpdifEncoder.h for design notes.

#include "SpdifEncoder.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

extern "C" {
#include <libavutil/error.h>
#include <libavutil/samplefmt.h>
}

namespace {

void LogAv(const char* what, int err)
{
  char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
  av_strerror(err, buf, sizeof buf);
  std::fprintf(stderr, "[SpdifEncoder] %s failed: %s (%d)\n", what, buf, err);
}

} // namespace

SpdifEncoder::SpdifEncoder()
{
  for (auto& gain : channelGainLinear_)
    gain.store(1.0f, std::memory_order_relaxed);
  for (size_t i = 0; i < 6; ++i)
  {
    peakLevels_[i].store(0.0f, std::memory_order_relaxed);
    rmsLevels_[i].store(0.0f, std::memory_order_relaxed);
  }
}

void SpdifEncoder::GetChannelLevels(float outPeaks[6], float outRms[6]) const
{
  for (size_t i = 0; i < 6; ++i)
  {
    outPeaks[i] = peakLevels_[i].load(std::memory_order_relaxed);
    outRms[i] = rmsLevels_[i].load(std::memory_order_relaxed);
  }
}

SpdifEncoder::FilterStatus SpdifEncoder::GetFilterStatus() const
{
  if (steeredUpmixer_)
  {
    const bool dynamicStereo = inLayout_.nb_channels > 2;
    if (upmixMode_ == Upmix::DsuNative51)
    {
      if (adaptiveMatrixNativeBypassed_) return FilterStatus::DsuSurroundNativeBypass;
      return dynamicStereo ? FilterStatus::DsuSurroundDynamicStereo : FilterStatus::DsuSurroundStereo;
    }
    if (upmixMode_ == Upmix::AuroMaticNative51)
    {
      if (adaptiveMatrixNativeBypassed_) return FilterStatus::AuroMaticNativeBypass;
      return dynamicStereo ? FilterStatus::AuroMaticDynamicStereo : FilterStatus::AuroMaticStereo;
    }
    if (upmixMode_ == Upmix::ProLogic2Native51)
    {
      if (adaptiveMatrixNativeBypassed_) return FilterStatus::ProLogic2NativeBypass;
      return dynamicStereo ? FilterStatus::ProLogic2DynamicStereo : FilterStatus::ProLogic2Stereo;
    }
    if (adaptiveMatrixNativeBypassed_) return FilterStatus::AdaptiveSurroundNativeBypass;
    return dynamicStereo ? FilterStatus::AdaptiveSurroundDynamicStereo
                         : FilterStatus::AdaptiveSurroundStereo;
  }
  if (ffmpegSurroundNative51_)
  {
    if (!dynamicUpmix_)
      return useFilter_ ? FilterStatus::FfmpegSurroundStereo : FilterStatus::Disabled;
    if (dynamicFilterBypassed_)
      return FilterStatus::FfmpegSurroundNativeBypass;
    if (dynamicFilterNeedsWarmup_ || !dynamicFilterPrimed_)
      return FilterStatus::FfmpegSurroundWarming;
    return dynamicFilterActive_
        ? FilterStatus::FfmpegSurroundDynamicStereo
        : FilterStatus::FfmpegSurroundWarming;
  }
  if (speakerFoldDownActive_)
    return FilterStatus::SpeakerLayoutCenterFoldDown;
  if (speakerLayoutUpmixActive_)
    return FilterStatus::SpeakerLayoutCenterlessUpmix;
  if (timeDomain_)
  {
    if (!timeDomainMatrixDetected_)
      return FilterStatus::TimeDomainWaiting;
    return timeDomainMatrixApplied_
        ? FilterStatus::TimeDomainMatrix
        : FilterStatus::TimeDomainNativeBypass;
  }
  if (useFilter_)
    return FilterStatus::StereoUpmix;
  if (!dynamicUpmix_)
    return FilterStatus::Disabled;
  if (dynamicFilterBypassed_)
    return FilterStatus::NativeBypass;
  if (dynamicFilterNeedsWarmup_ || !dynamicFilterPrimed_)
    return FilterStatus::Warming;
  if (dynamicFilterActive_)
    return FilterStatus::DynamicStereo;
  return FilterStatus::HoldPrewarm;
}

uint32_t SpdifEncoder::FilterFifoFrames() const
{
  return fifo_ ? static_cast<uint32_t>(std::max(0, av_audio_fifo_size(fifo_))) : 0;
}

uint32_t SpdifEncoder::FilterFifoTargetFrames() const
{
  if (steeredUpmixer_)
    return 0;
  if (!useFilter_ && !dynamicUpmix_)
    return 0;
  const int minimum = std::max(framesPerPacket_, surroundHopFrames_);
  return static_cast<uint32_t>(minimum + framesPerPacket_);
}

uint32_t SpdifEncoder::FilterHopFrames() const
{
  if (steeredUpmixer_)
    return 0;
  return (useFilter_ || dynamicUpmix_)
      ? static_cast<uint32_t>(surroundHopFrames_) : 0;
}

void SpdifEncoder::SetChannelGainsDb(const std::array<float, 6>& gainsDb)
{
  for (size_t i = 0; i < channelGainLinear_.size(); ++i)
  {
    const float db = std::clamp(gainsDb[i], -60.0f, 0.0f);
    const float linear = (db <= -60.0f) ? 0.0f : std::pow(10.0f, db / 20.0f);
    channelGainLinear_[i].store(linear, std::memory_order_relaxed);
  }
}

void SpdifEncoder::ApplyTimeDomainUpmix(AVFrame* target)
{
  if (!target || !target->extended_data || !codecCtx_ || codecCtx_->ch_layout.nb_channels < 6)
    return;
  float* fl  = reinterpret_cast<float*>(target->extended_data[0]);
  float* fr  = reinterpret_cast<float*>(target->extended_data[1]);
  float* fc  = reinterpret_cast<float*>(target->extended_data[2]);
  float* lfe = reinterpret_cast<float*>(target->extended_data[3]);
  float* sl  = reinterpret_cast<float*>(target->extended_data[4]);
  float* sr  = reinterpret_cast<float*>(target->extended_data[5]);
  if (!fl || !fr || !fc || !lfe || !sl || !sr)
    return;

  // The filter state persists across 256-sample calls.
  const float alpha = 1.0f - std::exp(-2.0f * 3.14159265358979323846f *
                                      120.0f / static_cast<float>(sampleRate_));
  constexpr float kMinus3dB = 0.70710678f;
  for (int i = 0; i < target->nb_samples; ++i)
  {
    const float left = fl[i], right = fr[i];
    const float mid = 0.5f * (left + right);
    const float side = 0.5f * (left - right);
    fc[i] = mid * kMinus3dB;
    sl[i] = side * kMinus3dB;
    sr[i] = -side * kMinus3dB;
    lfeFilterState_ += alpha * (mid - lfeFilterState_);
    lfe[i] = lfeFilterState_ * 0.31622777f;
  }
}

void SpdifEncoder::ApplyAdaptiveMatrixUpmix(AVFrame* target)
{
  if (!target || !target->extended_data || !codecCtx_ ||
      codecCtx_->ch_layout.nb_channels < 6 || sampleRate_ <= 0)
    return;

  float* fl = reinterpret_cast<float*>(target->extended_data[0]);
  float* fr = reinterpret_cast<float*>(target->extended_data[1]);
  float* fc = reinterpret_cast<float*>(target->extended_data[2]);
  float* lfe = reinterpret_cast<float*>(target->extended_data[3]);
  float* sl = reinterpret_cast<float*>(target->extended_data[4]);
  float* sr = reinterpret_cast<float*>(target->extended_data[5]);
  if (!fl || !fr || !fc || !lfe || !sl || !sr)
    return;

  // Three complementary bands are formed with first-order low-pass crossovers:
  // <220 Hz, 220 Hz-3.2 kHz, and >3.2 kHz. Smoothed per-band energy/correlation
  // drives the steering matrix, so routing does not jump with individual samples.
  constexpr float kPi = 3.14159265358979323846f;
  const float alphaLow = 1.0f - std::exp(-2.0f * kPi * 220.0f / sampleRate_);
  const float alphaUpper = 1.0f - std::exp(-2.0f * kPi * 3200.0f / sampleRate_);
  const float alphaLfe = 1.0f - std::exp(-2.0f * kPi * 120.0f / sampleRate_);
  const float alphaEnergy = 1.0f - std::exp(-1.0f / (0.045f * sampleRate_));
  const float alphaSteer = 1.0f - std::exp(-1.0f / (0.025f * sampleRate_));

  for (int i = 0; i < target->nb_samples; ++i)
  {
    const float left = fl[i];
    const float right = fr[i];

    adaptiveLowL_ += alphaLow * (left - adaptiveLowL_);
    adaptiveLowR_ += alphaLow * (right - adaptiveLowR_);
    adaptiveUpperL_ += alphaUpper * (left - adaptiveUpperL_);
    adaptiveUpperR_ += alphaUpper * (right - adaptiveUpperR_);

    const float leftBand[3] = {
      adaptiveLowL_,
      adaptiveUpperL_ - adaptiveLowL_,
      left - adaptiveUpperL_
    };
    const float rightBand[3] = {
      adaptiveLowR_,
      adaptiveUpperR_ - adaptiveLowR_,
      right - adaptiveUpperR_
    };
    float midBand[3]{};
    float sideBand[3]{};
    float steering[3]{};

    for (int band = 0; band < 3; ++band)
    {
      const float l = leftBand[band];
      const float r = rightBand[band];
      const float mid = 0.5f * (l + r);
      const float side = 0.5f * (l - r);
      midBand[band] = mid;
      sideBand[band] = side;

      adaptiveEnergyL_[band] += alphaEnergy * (l * l - adaptiveEnergyL_[band]);
      adaptiveEnergyR_[band] += alphaEnergy * (r * r - adaptiveEnergyR_[band]);
      adaptiveCross_[band] += alphaEnergy *
          (l * r - adaptiveCross_[band]);
      adaptiveMidEnergy_[band] += alphaEnergy *
          (mid * mid - adaptiveMidEnergy_[band]);
      adaptiveSideEnergy_[band] += alphaEnergy *
          (side * side - adaptiveSideEnergy_[band]);

      const float denominator =
          std::sqrt(std::max(1.0e-12f,
              adaptiveEnergyL_[band] * adaptiveEnergyR_[band]));
      const float correlation = std::clamp(
          adaptiveCross_[band] / denominator, -1.0f, 1.0f);
      const float balance = std::clamp(
          std::fabs(adaptiveEnergyL_[band] - adaptiveEnergyR_[band]) /
          (adaptiveEnergyL_[band] + adaptiveEnergyR_[band] + 1.0e-12f),
          0.0f, 1.0f);
      const float width = std::sqrt(std::clamp(
          adaptiveSideEnergy_[band] /
          (adaptiveMidEnergy_[band] + adaptiveSideEnergy_[band] + 1.0e-12f),
          0.0f, 1.0f));

      // Strongly correlated mono/center material stays at the front. Wide or
      // anti-correlated material is steered to the rear, while hard-panned
      // material is kept predominantly on its original front side.
      const float antiPhaseCue = std::max(0.0f, -correlation);
      const float rawSteer = std::clamp(
          width * (0.82f + 0.18f * antiPhaseCue) * (1.0f - 0.93f * balance),
          0.0f, 0.98f);
      adaptiveSteer_[band] += alphaSteer * (rawSteer - adaptiveSteer_[band]);
      steering[band] = adaptiveSteer_[band];
    }

    // Schroeder-style all-pass decorrelation is applied only to the diffuse
    // mid/high ambience sent to the rear pair. It creates distinct rear
    // waveforms without a block FFT or a fixed look-ahead buffer.
    const float diffuseInput =
        0.72f * midBand[1] + 0.28f * midBand[2] + 0.10f * midBand[0];
    const float diffuseLeft =
        adaptiveDiffusers_[1].Process(adaptiveDiffusers_[0].Process(diffuseInput));
    const float diffuseRight =
        adaptiveDiffusers_[3].Process(adaptiveDiffusers_[2].Process(diffuseInput));
    const float ambienceSteer = std::max(steering[1], steering[2]);

    const float rearLeft =
        0.22f * sideBand[0] * steering[0] +
        0.58f * sideBand[1] * steering[1] +
        0.46f * sideBand[2] * steering[2] +
        0.20f * diffuseLeft * ambienceSteer;
    const float rearRight =
       -0.22f * sideBand[0] * steering[0] -
        0.58f * sideBand[1] * steering[1] -
        0.46f * sideBand[2] * steering[2] +
        0.20f * diffuseRight * ambienceSteer;

    const float center =
        0.45f * midBand[0] + 0.70710678f * midBand[1] +
        0.50f * midBand[2];
    const float monoLow = 0.5f * (adaptiveLowL_ + adaptiveLowR_);
    adaptiveLfeState_ += alphaLfe * (monoLow - adaptiveLfeState_);

    // Preserve the original stereo image at the front. The center and rear
    // channels carry extracted center/width cues rather than copies of FL/FR.
    fl[i] = 0.92f * left + 0.06f * midBand[1];
    fr[i] = 0.92f * right + 0.06f * midBand[1];
    fc[i] = center;
    lfe[i] = 0.28f * adaptiveLfeState_;
    sl[i] = rearLeft;
    sr[i] = rearRight;
  }
}


void SpdifEncoder::ApplyDsuUpmix(AVFrame* target)
{
  if (!target || !target->extended_data || !codecCtx_ ||
      codecCtx_->ch_layout.nb_channels < 6 || sampleRate_ <= 0)
    return;

  float* fl = reinterpret_cast<float*>(target->extended_data[0]);
  float* fr = reinterpret_cast<float*>(target->extended_data[1]);
  float* fc = reinterpret_cast<float*>(target->extended_data[2]);
  float* lfe = reinterpret_cast<float*>(target->extended_data[3]);
  float* sl = reinterpret_cast<float*>(target->extended_data[4]);
  float* sr = reinterpret_cast<float*>(target->extended_data[5]);
  if (!fl || !fr || !fc || !lfe || !sl || !sr)
    return;

  // Public DSU material describes frequency-domain, perceptually spaced,
  // independently steered bands. This implementation approximates that
  // architecture with a low-latency complementary IIR filterbank: eight
  // logarithmically spaced crossovers create nine independently analysed bands.
  // It deliberately avoids using Dolby's undisclosed coefficients or code.
  constexpr std::array<float, 8> kCrossovers{
      90.0f, 180.0f, 360.0f, 720.0f, 1440.0f, 2880.0f, 5760.0f, 11520.0f};
  constexpr float kPi = 3.14159265358979323846f;
  const float alphaEnergy = 1.0f - std::exp(-1.0f / (0.055f * sampleRate_));
  const float alphaSteer = 1.0f - std::exp(-1.0f / (0.035f * sampleRate_));
  const float alphaLfe = 1.0f - std::exp(-2.0f * kPi * 120.0f / sampleRate_);

  for (int i = 0; i < target->nb_samples; ++i)
  {
    const float left = fl[i];
    const float right = fr[i];
    std::array<float, 9> bandL{};
    std::array<float, 9> bandR{};

    for (std::size_t x = 0; x < kCrossovers.size(); ++x)
    {
      const float alpha = 1.0f - std::exp(-2.0f * kPi * kCrossovers[x] / sampleRate_);
      const float previousL = dsuLowL_[x];
      const float previousR = dsuLowR_[x];
      dsuLowL_[x] += alpha * (left - dsuLowL_[x]);
      dsuLowR_[x] += alpha * (right - dsuLowR_[x]);
      bandL[x] = dsuLowL_[x] - previousL;
      bandR[x] = dsuLowR_[x] - previousR;
    }
    // Re-form exact complementary bands from adjacent low-pass outputs.
    bandL[0] = dsuLowL_[0];
    bandR[0] = dsuLowR_[0];
    for (std::size_t x = 1; x < kCrossovers.size(); ++x)
    {
      bandL[x] = dsuLowL_[x] - dsuLowL_[x - 1];
      bandR[x] = dsuLowR_[x] - dsuLowR_[x - 1];
    }
    bandL[8] = left - dsuLowL_[7];
    bandR[8] = right - dsuLowR_[7];

    float center = 0.0f;
    float rearLeft = 0.0f;
    float rearRight = 0.0f;
    float diffuseInput = 0.0f;
    float overallAmbience = 0.0f;
    float lowForLfe = 0.0f;

    for (std::size_t band = 0; band < bandL.size(); ++band)
    {
      const float l = bandL[band];
      const float r = bandR[band];
      const float mid = 0.5f * (l + r);
      const float side = 0.5f * (l - r);

      dsuEnergyL_[band] += alphaEnergy * (l * l - dsuEnergyL_[band]);
      dsuEnergyR_[band] += alphaEnergy * (r * r - dsuEnergyR_[band]);
      dsuCross_[band] += alphaEnergy * (l * r - dsuCross_[band]);
      dsuMidEnergy_[band] += alphaEnergy * (mid * mid - dsuMidEnergy_[band]);
      dsuSideEnergy_[band] += alphaEnergy * (side * side - dsuSideEnergy_[band]);

      const float denominator = std::sqrt(std::max(
          1.0e-12f, dsuEnergyL_[band] * dsuEnergyR_[band]));
      const float correlation = std::clamp(dsuCross_[band] / denominator, -1.0f, 1.0f);
      const float balance = std::clamp(
          std::fabs(dsuEnergyL_[band] - dsuEnergyR_[band]) /
          (dsuEnergyL_[band] + dsuEnergyR_[band] + 1.0e-12f), 0.0f, 1.0f);
      const float width = std::sqrt(std::clamp(
          dsuSideEnergy_[band] /
          (dsuMidEnergy_[band] + dsuSideEnergy_[band] + 1.0e-12f), 0.0f, 1.0f));

      const float envelope = std::sqrt(dsuEnergyL_[band] + dsuEnergyR_[band] + 1.0e-12f);
      const float crest = std::clamp(std::sqrt(l * l + r * r) / (envelope + 1.0e-6f),
                                     0.0f, 4.0f);
      dsuTransient_[band] += 0.12f * (crest - dsuTransient_[band]);
      const float transientGuard = std::clamp(
          1.0f - 0.12f * std::max(0.0f, dsuTransient_[band] - 1.0f), 0.55f, 1.0f);

      // Per-band steering: coherent, centered material is anchored to the
      // front center; wide and anti-correlated material is preferentially
      // expanded into the rear field. Hard-panned content remains front-biased.
      const float centered = std::clamp((correlation - 0.05f) / 0.95f, 0.0f, 1.0f) *
                             (1.0f - 0.82f * balance);
      const float rearSteer = std::clamp(
          0.06f + 0.70f * width + 0.28f * std::max(0.0f, -correlation) -
          0.24f * balance, 0.0f, 0.90f) * transientGuard;
      dsuSteer_[band] += alphaSteer * (rearSteer - dsuSteer_[band]);

      center += mid * (0.48f * centered);
      rearLeft += (0.46f * side + 0.16f * mid) * dsuSteer_[band];
      rearRight += (-0.46f * side + 0.16f * mid) * dsuSteer_[band];
      diffuseInput += mid * (0.12f + 0.22f * dsuSteer_[band]);
      overallAmbience = std::max(overallAmbience, dsuSteer_[band]);
      if (band < 2)
        lowForLfe += mid * (band == 0 ? 0.72f : 0.28f);
    }

    const float diffuseLeft =
        dsuDiffusers_[1].Process(dsuDiffusers_[0].Process(diffuseInput));
    const float diffuseRight =
        dsuDiffusers_[3].Process(dsuDiffusers_[2].Process(diffuseInput));
    rearLeft += 0.20f * diffuseLeft * overallAmbience;
    rearRight += 0.20f * diffuseRight * overallAmbience;

    dsuLfeState_ += alphaLfe * (lowForLfe - dsuLfeState_);
    // Keep the original stereo front image intact; the additional channels
    // are matrix-derived supplements, not replacements for the source pair.
    fc[i] = center;
    lfe[i] = 0.22f * dsuLfeState_;
    sl[i] = std::clamp(rearLeft, -0.95f, 0.95f);
    sr[i] = std::clamp(rearRight, -0.95f, 0.95f);
  }
}

void SpdifEncoder::ApplyAuroMaticUpmix(AVFrame* target)
{
  if (!target || !target->extended_data || !codecCtx_ ||
      codecCtx_->ch_layout.nb_channels < 6 || sampleRate_ <= 0)
    return;

  float* fl = reinterpret_cast<float*>(target->extended_data[0]);
  float* fr = reinterpret_cast<float*>(target->extended_data[1]);
  float* fc = reinterpret_cast<float*>(target->extended_data[2]);
  float* lfe = reinterpret_cast<float*>(target->extended_data[3]);
  float* sl = reinterpret_cast<float*>(target->extended_data[4]);
  float* sr = reinterpret_cast<float*>(target->extended_data[5]);
  if (!fl || !fr || !fc || !lfe || !sl || !sr)
    return;

  // Auro's public engine white paper says the source channels are kept intact
  // and adaptively placed in a recording-like 3D environment. Auro-Matic Pro
  // also publicly describes early-reflection patterns and content presets.
  // This 5.1 adaptation keeps FL/FR bit-identical and adds a medium-strength
  // early-reflection/diffuse field to the horizontal surround pair. It cannot
  // synthesize real height channels inside a six-channel AC-3/DTS 5.1 carrier.
  constexpr float kPi = 3.14159265358979323846f;
  const float alphaEnergy = 1.0f - std::exp(-1.0f / (0.080f * sampleRate_));
  const float alphaLfe = 1.0f - std::exp(-2.0f * kPi * 120.0f / sampleRate_);
  const float reflectionStrength = 0.62f; // Medium-style default; no proprietary preset coefficients.

  const std::size_t tap7 = static_cast<std::size_t>(sampleRate_ * 0.0073f);
  const std::size_t tap13 = static_cast<std::size_t>(sampleRate_ * 0.0131f);
  const std::size_t tap21 = static_cast<std::size_t>(sampleRate_ * 0.0217f);
  const std::size_t tap32 = static_cast<std::size_t>(sampleRate_ * 0.0329f);
  const std::size_t tap45 = static_cast<std::size_t>(sampleRate_ * 0.0451f);

  for (int i = 0; i < target->nb_samples; ++i)
  {
    const float left = fl[i];
    const float right = fr[i];
    const float mid = 0.5f * (left + right);
    const float side = 0.5f * (left - right);

    const float midPower = mid * mid;
    const float sidePower = side * side;
    auroEnergyMid_ += alphaEnergy * (midPower - auroEnergyMid_);
    auroEnergySide_ += alphaEnergy * (sidePower - auroEnergySide_);
    const float width = std::sqrt(std::clamp(
        auroEnergySide_ / (auroEnergyMid_ + auroEnergySide_ + 1.0e-12f), 0.0f, 1.0f));
    const float totalEnv = std::sqrt(auroEnergyMid_ + auroEnergySide_ + 1.0e-12f);
    const float crest = std::clamp(std::sqrt(midPower + sidePower) /
                                   (totalEnv + 1.0e-6f), 0.0f, 4.0f);
    const float transientGuard = std::clamp(1.0f - 0.10f * std::max(0.0f, crest - 1.0f),
                                            0.62f, 1.0f);
    const float roomGain = reflectionStrength *
        std::clamp(0.42f + 0.36f * width, 0.35f, 0.88f) * transientGuard;

    auroDelayL_.Push(left);
    auroDelayR_.Push(right);
    const float earlyLeft =
        0.38f * auroDelayL_.Read(tap7) +
        0.24f * auroDelayR_.Read(tap13) +
        0.20f * auroDelayL_.Read(tap21) +
        0.10f * auroDelayR_.Read(tap32) +
        0.08f * auroDelayL_.Read(tap45);
    const float earlyRight =
        0.38f * auroDelayR_.Read(tap7) +
        0.24f * auroDelayL_.Read(tap13) +
        0.20f * auroDelayR_.Read(tap21) +
        0.10f * auroDelayL_.Read(tap32) +
        0.08f * auroDelayR_.Read(tap45);

    const float diffuseInput = 0.66f * mid + 0.34f * side;
    const float diffuseLeft =
        auroDiffusers_[1].Process(auroDiffusers_[0].Process(diffuseInput));
    const float diffuseRight =
        auroDiffusers_[3].Process(auroDiffusers_[2].Process(diffuseInput));

    // The center generator is intentionally conservative. It adds a stable
    // center image without subtracting or steering the original FL/FR program.
    const float centerCue = std::clamp(
        auroEnergyMid_ / (auroEnergyMid_ + auroEnergySide_ + 1.0e-12f),
        0.0f, 1.0f);
    fc[i] = 0.38f * mid * centerCue;
    sl[i] = std::clamp(roomGain * (0.64f * earlyLeft + 0.22f * diffuseLeft +
                                   0.10f * side), -0.90f, 0.90f);
    sr[i] = std::clamp(roomGain * (0.64f * earlyRight + 0.22f * diffuseRight -
                                   0.10f * side), -0.90f, 0.90f);

    auroLfeState_ += alphaLfe * (mid - auroLfeState_);
    lfe[i] = 0.20f * auroLfeState_;
  }
}

void SpdifEncoder::ApplyProLogic2Upmix(AVFrame* target)
{
  if (!target || !target->extended_data || !codecCtx_ ||
      codecCtx_->ch_layout.nb_channels < 6 || sampleRate_ <= 0)
    return;

  float* fl = reinterpret_cast<float*>(target->extended_data[0]);
  float* fr = reinterpret_cast<float*>(target->extended_data[1]);
  float* fc = reinterpret_cast<float*>(target->extended_data[2]);
  float* lfe = reinterpret_cast<float*>(target->extended_data[3]);
  float* sl = reinterpret_cast<float*>(target->extended_data[4]);
  float* sr = reinterpret_cast<float*>(target->extended_data[5]);
  if (!fl || !fr || !fc || !lfe || !sl || !sr)
    return;

  // Public PLII-related patents describe adaptive steering from L/R/C/S power
  // estimates, center-width/dimension/panorama controls, delayed surround paths,
  // and surround low-pass filtering around 7 kHz. This is a new implementation
  // of those published principles, not Dolby's licensed decoder or coefficients.
  constexpr std::array<float, 5> kCrossovers{250.0f, 600.0f, 1500.0f, 3500.0f, 7000.0f};
  constexpr float kPi = 3.14159265358979323846f;
  const float alphaEnergy = 1.0f - std::exp(-1.0f / (0.045f * sampleRate_));
  const float alphaSteer = 1.0f - std::exp(-1.0f / (0.020f * sampleRate_));
  const float alphaLfe = 1.0f - std::exp(-2.0f * kPi * 120.0f / sampleRate_);
  const float alphaSurround = 1.0f - std::exp(-2.0f * kPi * 7000.0f / sampleRate_);
  const std::size_t surroundDelay = static_cast<std::size_t>(sampleRate_ * 0.010f);

  for (int i = 0; i < target->nb_samples; ++i)
  {
    const float left = fl[i];
    const float right = fr[i];
    std::array<float, 6> bandL{};
    std::array<float, 6> bandR{};

    for (std::size_t x = 0; x < kCrossovers.size(); ++x)
    {
      const float alpha = 1.0f - std::exp(-2.0f * kPi * kCrossovers[x] / sampleRate_);
      pl2LowL_[x] += alpha * (left - pl2LowL_[x]);
      pl2LowR_[x] += alpha * (right - pl2LowR_[x]);
    }
    bandL[0] = pl2LowL_[0];
    bandR[0] = pl2LowR_[0];
    for (std::size_t x = 1; x < kCrossovers.size(); ++x)
    {
      bandL[x] = pl2LowL_[x] - pl2LowL_[x - 1];
      bandR[x] = pl2LowR_[x] - pl2LowR_[x - 1];
    }
    bandL[5] = left - pl2LowL_[4];
    bandR[5] = right - pl2LowR_[4];

    float center = 0.0f;
    float surroundLeft = 0.0f;
    float surroundRight = 0.0f;
    float lfeInput = 0.0f;

    for (std::size_t band = 0; band < bandL.size(); ++band)
    {
      const float l = bandL[band];
      const float r = bandR[band];
      const float mid = 0.5f * (l + r);
      const float side = 0.5f * (l - r);

      pl2EnergyL_[band] += alphaEnergy * (l * l - pl2EnergyL_[band]);
      pl2EnergyR_[band] += alphaEnergy * (r * r - pl2EnergyR_[band]);
      pl2Cross_[band] += alphaEnergy * (l * r - pl2Cross_[band]);
      pl2MidEnergy_[band] += alphaEnergy * (mid * mid - pl2MidEnergy_[band]);
      pl2SideEnergy_[band] += alphaEnergy * (side * side - pl2SideEnergy_[band]);

      const float balance = std::clamp(
          std::fabs(pl2EnergyL_[band] - pl2EnergyR_[band]) /
          (pl2EnergyL_[band] + pl2EnergyR_[band] + 1.0e-12f), 0.0f, 1.0f);
      const float midEnergy = pl2MidEnergy_[band];
      const float sideEnergy = pl2SideEnergy_[band];
      const float direction = (midEnergy - sideEnergy) /
                              (midEnergy + sideEnergy + 1.0e-12f);
      const float correlation = std::clamp(
          pl2Cross_[band] /
          std::sqrt(std::max(1.0e-12f, pl2EnergyL_[band] * pl2EnergyR_[band])),
          -1.0f, 1.0f);
      const float frontDominance = std::clamp((direction - 0.10f) / 0.90f, 0.0f, 1.0f);
      const float rearDominance = std::clamp((-direction + 0.08f) / 0.92f, 0.0f, 1.0f);
      const float centerGain = frontDominance * std::clamp(
          (correlation + 0.15f) / 1.15f, 0.0f, 1.0f) * (1.0f - 0.88f * balance);
      const float width = std::sqrt(std::clamp(
          sideEnergy / (midEnergy + sideEnergy + 1.0e-12f), 0.0f, 1.0f));
      const float rearGain = std::clamp(
          0.12f + rearDominance * (0.72f - 0.22f * balance) +
          0.18f * std::max(0.0f, -correlation) + 0.10f * width,
          0.0f, 0.92f);
      pl2Steer_[band] += alphaSteer * (rearGain - pl2Steer_[band]);

      center += mid * (0.70710678f * centerGain);
      surroundLeft += (0.76f * side + 0.08f * mid) * pl2Steer_[band];
      surroundRight += (-0.76f * side + 0.08f * mid) * pl2Steer_[band];
      if (band < 2)
        lfeInput += mid * (band == 0 ? 0.75f : 0.25f);
    }

    // PLII-style surrounds are delayed and band-limited before L/R diffusion.
    pl2SurroundLowL_ += alphaSurround * (surroundLeft - pl2SurroundLowL_);
    pl2SurroundLowR_ += alphaSurround * (surroundRight - pl2SurroundLowR_);
    pl2DelayL_.Push(pl2SurroundLowL_);
    pl2DelayR_.Push(pl2SurroundLowR_);
    const float delayedLeft = pl2DelayL_.Read(surroundDelay);
    const float delayedRight = pl2DelayR_.Read(surroundDelay);
    const float diffuseLeft = pl2Diffusers_[1].Process(
        pl2Diffusers_[0].Process(0.5f * (delayedLeft + delayedRight)));
    const float diffuseRight = pl2Diffusers_[3].Process(
        pl2Diffusers_[2].Process(0.5f * (delayedLeft + delayedRight)));

    fc[i] = center;
    sl[i] = std::clamp(0.70f * delayedLeft + 0.22f * diffuseLeft, -0.90f, 0.90f);
    sr[i] = std::clamp(0.70f * delayedRight + 0.22f * diffuseRight, -0.90f, 0.90f);
    pl2LfeState_ += alphaLfe * (lfeInput - pl2LfeState_);
    lfe[i] = 0.22f * pl2LfeState_;
  }
}

void SpdifEncoder::ApplySelectedSteeredUpmix(AVFrame* target)
{
  switch (upmixMode_)
  {
    case Upmix::DsuNative51: ApplyDsuUpmix(target); break;
    case Upmix::AuroMaticNative51: ApplyAuroMaticUpmix(target); break;
    case Upmix::ProLogic2Native51: ApplyProLogic2Upmix(target); break;
    default: ApplyAdaptiveMatrixUpmix(target); break;
  }
}

void SpdifEncoder::ResetSteeredUpmixState()
{
  adaptiveLowL_ = adaptiveLowR_ = 0.0f;
  adaptiveUpperL_ = adaptiveUpperR_ = 0.0f;
  adaptiveLfeState_ = 0.0f;
  adaptiveEnergyL_.fill(0.0f);
  adaptiveEnergyR_.fill(0.0f);
  adaptiveCross_.fill(0.0f);
  adaptiveMidEnergy_.fill(0.0f);
  adaptiveSideEnergy_.fill(0.0f);
  adaptiveSteer_.fill(0.0f);
  for (auto& diffuser : adaptiveDiffusers_) diffuser.Reset();

  dsuLowL_.fill(0.0f);
  dsuLowR_.fill(0.0f);
  dsuEnergyL_.fill(0.0f);
  dsuEnergyR_.fill(0.0f);
  dsuCross_.fill(0.0f);
  dsuMidEnergy_.fill(0.0f);
  dsuSideEnergy_.fill(0.0f);
  dsuSteer_.fill(0.0f);
  dsuTransient_.fill(0.0f);
  dsuLfeState_ = 0.0f;
  for (auto& diffuser : dsuDiffusers_) diffuser.Reset();

  auroDelayL_.Reset();
  auroDelayR_.Reset();
  auroEnergyMid_ = auroEnergySide_ = auroLfeState_ = 0.0f;
  for (auto& diffuser : auroDiffusers_) diffuser.Reset();

  pl2LowL_.fill(0.0f);
  pl2LowR_.fill(0.0f);
  pl2EnergyL_.fill(0.0f);
  pl2EnergyR_.fill(0.0f);
  pl2Cross_.fill(0.0f);
  pl2MidEnergy_.fill(0.0f);
  pl2SideEnergy_.fill(0.0f);
  pl2Steer_.fill(0.0f);
  pl2DelayL_.Reset();
  pl2DelayR_.Reset();
  pl2LfeState_ = 0.0f;
  pl2SurroundLowL_ = pl2SurroundLowR_ = 0.0f;
  for (auto& diffuser : pl2Diffusers_) diffuser.Reset();
}

void SpdifEncoder::ApplySpeakerLayoutFoldDown(AVFrame* target)
{
  if (!target || !target->extended_data || !codecCtx_ ||
      codecCtx_->ch_layout.nb_channels < 6)
    return;

  float* fl  = reinterpret_cast<float*>(target->extended_data[0]);
  float* fr  = reinterpret_cast<float*>(target->extended_data[1]);
  float* fc  = reinterpret_cast<float*>(target->extended_data[2]);
  float* lfe = reinterpret_cast<float*>(target->extended_data[3]);
  if (!fl || !fr || !fc || !lfe)
    return;

  // Centerless layouts fold half-amplitude Center into both fronts. The LFE
  // channel is retained in 4.1 and folded into the fronts only in 4.0.
  constexpr float kCenterToEachFront = 0.5f;
  constexpr float kLfeToEachFront = 0.5f;
  constexpr float kPeakCeiling = 1.0f;

  for (int i = 0; i < target->nb_samples; ++i)
  {
    const float lfeToFront = foldDownLfeToFront_ ? kLfeToEachFront * lfe[i] : 0.0f;
    const float left = fl[i] + kCenterToEachFront * fc[i] + lfeToFront;
    const float right = fr[i] + kCenterToEachFront * fc[i] + lfeToFront;

    // Bound only the two summed front samples. Native SL/SR are never touched.
    fl[i] = std::clamp(left, -kPeakCeiling, kPeakCeiling);
    fr[i] = std::clamp(right, -kPeakCeiling, kPeakCeiling);
  }

  // Both 4.1 and 4.0 omit the physical Center. Only 4.0 omits the Subwoofer.
  std::fill_n(fc, target->nb_samples, 0.0f);
  if (foldDownLfeToFront_)
    std::fill_n(lfe, target->nb_samples, 0.0f);

  speakerFoldDownActive_ = true;
}

void SpdifEncoder::ApplyChannelGainsAndComputeLevels(AVFrame* target)
{
  if (!target || !target->extended_data || !codecCtx_)
    return;
  const int channels = std::min(6, codecCtx_->ch_layout.nb_channels);
  for (int ch = 0; ch < channels; ++ch)
  {
    float* samples = reinterpret_cast<float*>(target->extended_data[ch]);
    if (!samples) continue;

    const float gain = channelGainLinear_[static_cast<size_t>(ch)].load(std::memory_order_relaxed);
    float peak = 0.0f;
    double sumSq = 0.0;
    if (gain <= 0.0f)
    {
      std::fill_n(samples, target->nb_samples, 0.0f);
    }
    else
    {
      const bool applyGain = gain < 0.999999f;
      for (int i = 0; i < target->nb_samples; ++i)
      {
        float sample = samples[i];
        if (applyGain)
        {
          sample *= gain;
          samples[i] = sample;
        }
        const float magnitude = std::fabs(sample);
        peak = std::max(peak, magnitude);
        sumSq += static_cast<double>(magnitude) * magnitude;
      }
    }

    const float rms = target->nb_samples > 0
        ? static_cast<float>(std::sqrt(sumSq / target->nb_samples)) : 0.0f;
    peakLevels_[static_cast<size_t>(ch)].store(peak, std::memory_order_relaxed);
    rmsLevels_[static_cast<size_t>(ch)].store(rms, std::memory_order_relaxed);
  }
}

SpdifEncoder::~SpdifEncoder()
{
  Close();
}

bool SpdifEncoder::Init(const Params& p)
{
  Close();

  av_channel_layout_copy(&inLayout_, &p.inLayout);
  surroundWindowSize_ = std::clamp(p.surroundWindowSize, 1024, 65536);
  surroundHopFrames_ = std::max(1, surroundWindowSize_ / 2);
  inSampleFmt_ = p.inSampleFmt;
  sampleRate_ = p.sampleRate;
  nextPts_ = 0;
  adaptiveDiffusers_[0].delay = std::clamp<std::size_t>(
      static_cast<std::size_t>(sampleRate_ * 0.0031), 8, 256);
  adaptiveDiffusers_[1].delay = std::clamp<std::size_t>(
      static_cast<std::size_t>(sampleRate_ * 0.0042), 8, 256);
  adaptiveDiffusers_[2].delay = std::clamp<std::size_t>(
      static_cast<std::size_t>(sampleRate_ * 0.0036), 8, 256);
  adaptiveDiffusers_[3].delay = std::clamp<std::size_t>(
      static_cast<std::size_t>(sampleRate_ * 0.0047), 8, 256);
  adaptiveDiffusers_[0].coefficient = 0.58f;
  adaptiveDiffusers_[1].coefficient = 0.63f;
  adaptiveDiffusers_[2].coefficient = -0.57f;
  adaptiveDiffusers_[3].coefficient = -0.61f;
  for (auto& diffuser : adaptiveDiffusers_) diffuser.Reset();

  for (std::size_t i = 0; i < dsuDiffusers_.size(); ++i)
  {
    dsuDiffusers_[i].delay = std::clamp<std::size_t>(
        static_cast<std::size_t>(sampleRate_ * (0.0027f + 0.0008f * i)), 8, 256);
    dsuDiffusers_[i].coefficient = (i < 2) ? (0.56f + 0.035f * i)
                                           : (-0.55f - 0.03f * (i - 2));
    dsuDiffusers_[i].Reset();
  }
  for (std::size_t i = 0; i < auroDiffusers_.size(); ++i)
  {
    auroDiffusers_[i].delay = std::clamp<std::size_t>(
        static_cast<std::size_t>(sampleRate_ * (0.0034f + 0.0009f * i)), 8, 256);
    auroDiffusers_[i].coefficient = (i < 2) ? (0.60f + 0.025f * i)
                                            : (-0.58f - 0.025f * (i - 2));
    auroDiffusers_[i].Reset();
  }
  for (std::size_t i = 0; i < pl2Diffusers_.size(); ++i)
  {
    pl2Diffusers_[i].delay = std::clamp<std::size_t>(
        static_cast<std::size_t>(sampleRate_ * (0.0029f + 0.0011f * i)), 8, 256);
    pl2Diffusers_[i].coefficient = (i < 2) ? (0.57f + 0.03f * i)
                                           : (-0.56f - 0.03f * (i - 2));
    pl2Diffusers_[i].Reset();
  }

  useDts_ = (p.codec == Codec::DTS);
  const AVCodecID codecId = useDts_ ? AV_CODEC_ID_DTS : AV_CODEC_ID_AC3;
  const AVCodec* codec = avcodec_find_encoder(codecId);
  if (!codec)
  {
    std::fprintf(stderr, "[SpdifEncoder] %s encoder not found in this FFmpeg build\n",
                 useDts_ ? "DTS" : "AC3");
    return false;
  }

  codecCtx_ = avcodec_alloc_context3(codec);
  if (!codecCtx_)
    return false;

  codecCtx_->bit_rate = useDts_ ? p.dtsBitRate : p.bitRate;
  codecCtx_->sample_rate = p.sampleRate;
  codecCtx_->sample_fmt = useDts_ ? AV_SAMPLE_FMT_S32 : AV_SAMPLE_FMT_FLTP;
  codecCtx_->time_base = av_make_q(1, p.sampleRate);
  if (useDts_)
    codecCtx_->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;

  // The encoder (and S/PDIF) carry 5.1.
  AVChannelLayout enc51back = AV_CHANNEL_LAYOUT_5POINT1_BACK;
  AVChannelLayout enc51side = AV_CHANNEL_LAYOUT_5POINT1;
  av_channel_layout_copy(&codecCtx_->ch_layout, useDts_ ? &enc51side : &enc51back);

  int rc = avcodec_open2(codecCtx_, codec, nullptr);
  if (rc < 0)
  {
    av_channel_layout_uninit(&codecCtx_->ch_layout);
    av_channel_layout_copy(&codecCtx_->ch_layout, useDts_ ? &enc51back : &enc51side);
    rc = avcodec_open2(codecCtx_, codec, nullptr);
    if (rc < 0) { LogAv("avcodec_open2", rc); return false; }
  }

  framesPerPacket_ = codecCtx_->frame_size; // 1536 for AC3, 512 for DTS
  if (framesPerPacket_ <= 0 || (framesPerPacket_ % kPcmChunkFrames) != 0)
  {
    std::fprintf(stderr, "[SpdifEncoder] codec frame size %d is not divisible by the %d-sample DSP quantum\n",
                 framesPerPacket_, kPcmChunkFrames);
    return false;
  }
  processedFrames_ = 0;

  // Scratch frame holding the planar-float 5.1 samples. Both the swr path and the
  // surround-filter path fill this.
  frame_ = av_frame_alloc();
  if (!frame_) return false;
  frame_->format = AV_SAMPLE_FMT_FLTP;
  av_channel_layout_copy(&frame_->ch_layout, &codecCtx_->ch_layout);
  frame_->sample_rate = sampleRate_;
  frame_->nb_samples = framesPerPacket_;
  rc = av_frame_get_buffer(frame_, 0);
  if (rc < 0) { LogAv("av_frame_get_buffer", rc); return false; }

  chunkFrame_ = av_frame_alloc();
  if (!chunkFrame_) return false;
  chunkFrame_->format = AV_SAMPLE_FMT_FLTP;
  av_channel_layout_copy(&chunkFrame_->ch_layout, &codecCtx_->ch_layout);
  chunkFrame_->sample_rate = sampleRate_;
  chunkFrame_->nb_samples = kPcmChunkFrames;
  rc = av_frame_get_buffer(chunkFrame_, 0);
  if (rc < 0) { LogAv("av_frame_get_buffer(chunk)", rc); return false; }

  if (useDts_)
  {
    dtsFrame_ = av_frame_alloc();
    if (!dtsFrame_) return false;
    dtsFrame_->format = AV_SAMPLE_FMT_S32;
    av_channel_layout_copy(&dtsFrame_->ch_layout, &codecCtx_->ch_layout);
    dtsFrame_->sample_rate = sampleRate_;
    dtsFrame_->nb_samples = framesPerPacket_;
    rc = av_frame_get_buffer(dtsFrame_, 0);
    if (rc < 0) { LogAv("av_frame_get_buffer(DTS)", rc); return false; }

    rc = swr_alloc_set_opts2(&dtsS32Swr_,
                             &codecCtx_->ch_layout, AV_SAMPLE_FMT_S32, sampleRate_,
                             &codecCtx_->ch_layout, AV_SAMPLE_FMT_FLTP, sampleRate_,
                             0, nullptr);
    if (rc < 0 || !dtsS32Swr_) { LogAv("swr_alloc_set_opts2(DTS)", rc); return false; }
    rc = swr_init(dtsS32Swr_);
    if (rc < 0) { LogAv("swr_init(DTS)", rc); return false; }
  }

  // Input conditioning: either the `surround` upmix filter (stereo->5.1) or plain swr
  // convert/downmix. When input is already multichannel but upmix is requested, use
  // "dynamic" mode: keep both paths live and detect stereo content at runtime.
  upmixMode_ = p.upmix;
  dualStereo_ = (p.upmix == Upmix::DualStereo);
  // Dual Stereo intentionally bypasses the FFT-based surround filter and uses only
  // direct planar channel copies after the normal PCM -> 5.1 sample-format conversion.
  const bool isTimeDomain = (p.upmix == Upmix::TimeDomain ||
                             p.upmix == Upmix::TimeDomainNative51);
  const bool isFfmpegNative51 = (p.upmix == Upmix::FfmpegSurroundNative51);
  const bool isAdaptiveMatrixNative51 = (p.upmix == Upmix::AdaptiveMatrixNative51);
  const bool isDsuNative51 = (p.upmix == Upmix::DsuNative51);
  const bool isAuroMaticNative51 = (p.upmix == Upmix::AuroMaticNative51);
  const bool isProLogic2Native51 = (p.upmix == Upmix::ProLogic2Native51);
  const bool isSteeredUpmixer = (isAdaptiveMatrixNative51 || isDsuNative51 ||
                                 isAuroMaticNative51 || isProLogic2Native51);
  const bool wantUpmix = (p.upmix != Upmix::Off && !dualStereo_ && !isTimeDomain);
  alwaysUpmix_ = (p.upmix == Upmix::Always || p.upmix == Upmix::AlwaysFront);
  timeDomain_ = isTimeDomain;
  timeDomainNative51_ = (p.upmix == Upmix::TimeDomainNative51 ||
                          isFfmpegNative51 || isSteeredUpmixer);
  ffmpegSurroundNative51_ = isFfmpegNative51;
  adaptiveMatrixNative51_ = isAdaptiveMatrixNative51;
  dsuNative51_ = isDsuNative51;
  auroMaticNative51_ = isAuroMaticNative51;
  proLogic2Native51_ = isProLogic2Native51;
  steeredUpmixer_ = isSteeredUpmixer;
  adaptiveMatrixActive_ = false;
  adaptiveMatrixNativeBypassed_ = false;
  timeDomainNativeLocked_ = false;
  timeDomainNativeEnterFrames_ = 0;
  timeDomainNativeQuietFrames_ = 0;
  timeDomainMatrixDetected_ = false;
  timeDomainMatrixApplied_ = false;
  const bool speakerLayoutAwareMode =
      p.upmix == Upmix::Surround || p.upmix == Upmix::Always ||
      p.upmix == Upmix::TimeDomainNative51 || isFfmpegNative51 ||
      isSteeredUpmixer || p.upmix == Upmix::DualStereo;
  foldDownCenterToFront_ = p.foldDownCenterToFront && speakerLayoutAwareMode;
  foldDownLfeToFront_ = foldDownCenterToFront_ && p.foldDownLfeToFront;
  speakerFoldDownActive_ = false;
  speakerLayoutUpmixActive_ = false;
  lfeFilterState_ = 0.0f;
  useFilter_ = (wantUpmix && inLayout_.nb_channels <= 2 &&
                !isSteeredUpmixer);
  dynamicUpmix_ = (wantUpmix && inLayout_.nb_channels > 2);

  if (useFilter_)
  {
    av_channel_layout_copy(&filterInLayout_, &inLayout_);
    if (!BuildFilterGraph())
    {
      std::fprintf(stderr, "[SpdifEncoder] surround upmix unavailable; using plain upmix/downmix\n");
      useFilter_ = false;
      av_channel_layout_uninit(&filterInLayout_);
    }
  }
  if (dynamicUpmix_ && !isSteeredUpmixer)
  {
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    av_channel_layout_copy(&filterInLayout_, &stereo);
    if (!BuildFilterGraph())
    {
      std::fprintf(stderr, "[SpdifEncoder] dynamic upmix unavailable; multichannel passthrough only\n");
      dynamicUpmix_ = false;
      av_channel_layout_uninit(&filterInLayout_);
    }
    else
    {
      const int bps = av_get_bytes_per_sample(inSampleFmt_);
      stereoExtract_.resize(static_cast<size_t>(kPcmChunkFrames) * 2 * bps);
    }
  }
  if (!useFilter_)
  {
    // For ordinary 2-channel Dual Stereo input, convert only FL/FR to planar float.
    // The unused Center/LFE planes are zeroed and the rear planes are copied directly,
    // avoiding an unnecessary six-channel swresample matrix on every packet.
    if (dualStereo_ && inLayout_.nb_channels == 2)
    {
      AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
      rc = swr_alloc_set_opts2(&dualStereoSwr_, &stereo, AV_SAMPLE_FMT_FLTP, sampleRate_,
                               &inLayout_, inSampleFmt_, sampleRate_, 0, nullptr);
      if (rc < 0 || !dualStereoSwr_) { LogAv("swr_alloc_set_opts2(DualStereo)", rc); return false; }
      rc = swr_init(dualStereoSwr_);
      if (rc < 0) { LogAv("swr_init(DualStereo)", rc); return false; }
    }
    else
    {
      rc = swr_alloc_set_opts2(&swr_, &codecCtx_->ch_layout, AV_SAMPLE_FMT_FLTP, sampleRate_,
                               &inLayout_, inSampleFmt_, sampleRate_, 0, nullptr);
      if (rc < 0 || !swr_) { LogAv("swr_alloc_set_opts2", rc); return false; }
      rc = swr_init(swr_);
      if (rc < 0) { LogAv("swr_init", rc); return false; }
    }
  }

  pkt_ = av_packet_alloc();
  if (!pkt_) return false;

  rc = avformat_alloc_output_context2(&muxer_, nullptr, "spdif", nullptr);
  if (rc < 0 || !muxer_) { LogAv("avformat_alloc_output_context2(spdif)", rc); return false; }

  AVStream* st = avformat_new_stream(muxer_, nullptr);
  if (!st) { std::fprintf(stderr, "[SpdifEncoder] avformat_new_stream failed\n"); return false; }
  st->id = 0;
  st->time_base = codecCtx_->time_base;
  rc = avcodec_parameters_from_context(st->codecpar, codecCtx_);
  if (rc < 0) { LogAv("avcodec_parameters_from_context", rc); return false; }

  unsigned char* avioBuf = static_cast<unsigned char*>(av_malloc(kMaxBytesPerPacket));
  if (!avioBuf) return false;
  muxer_->pb = avio_alloc_context(avioBuf, kMaxBytesPerPacket, /*write_flag=*/1, this,
                                  /*read=*/nullptr, &WritePacketThunk, /*seek=*/nullptr);
  if (!muxer_->pb) { av_free(avioBuf); return false; }
  muxer_->flags |= AVFMT_FLAG_CUSTOM_IO;

  rc = avformat_write_header(muxer_, nullptr);
  if (rc < 0) { LogAv("avformat_write_header(spdif)", rc); return false; }

  if (dynamicUpmix_)
  {
    dynamicFilterBypassed_ = false;
    dynamicFilterNeedsWarmup_ = false;
    dynamicFilterWarmupFrames_ = 0;
    dynamicFilterActive_ = false;
    dynamicFilterPrimed_ = fifo_ &&
        av_audio_fifo_size(fifo_) >= std::max(framesPerPacket_, surroundHopFrames_);
  }

  return true;
}

void SpdifEncoder::Close()
{
  if (muxer_)
  {
    if (muxer_->pb)
      av_write_trailer(muxer_);
    if (muxer_->pb)
    {
      av_freep(&muxer_->pb->buffer);
      avio_context_free(&muxer_->pb);
    }
    avformat_free_context(muxer_);
    muxer_ = nullptr;
  }
  if (graph_)     avfilter_graph_free(&graph_);
  fsrc_ = fsink_ = nullptr;
  if (filterInputFrame_) av_frame_free(&filterInputFrame_);
  filterInputPts_ = 0;
  surroundWindowSize_ = 4096;
  surroundHopFrames_ = kSurroundFilterHopFrames;
  if (fifo_)      { av_audio_fifo_free(fifo_); fifo_ = nullptr; }
  processedFrames_ = 0;
  if (filtFrame_) av_frame_free(&filtFrame_);
  if (chunkFrame_) av_frame_free(&chunkFrame_);
  useFilter_ = false;
  useDts_ = false;
  timeDomain_ = false;
  timeDomainNative51_ = false;
  ffmpegSurroundNative51_ = false;
  adaptiveMatrixNative51_ = false;
  dsuNative51_ = false;
  auroMaticNative51_ = false;
  proLogic2Native51_ = false;
  steeredUpmixer_ = false;
  adaptiveMatrixActive_ = false;
  adaptiveMatrixNativeBypassed_ = false;
  ResetSteeredUpmixState();
  timeDomainNativeLocked_ = false;
  timeDomainNativeEnterFrames_ = 0;
  timeDomainNativeQuietFrames_ = 0;
  timeDomainMatrixDetected_ = false;
  timeDomainMatrixApplied_ = false;
  foldDownCenterToFront_ = false;
  foldDownLfeToFront_ = false;
  speakerFoldDownActive_ = false;
  speakerLayoutUpmixActive_ = false;
  lfeFilterState_ = 0.0f;
  dynamicUpmix_ = false;
  alwaysUpmix_ = false;
  dualStereo_ = false;
  dynamicFilterBypassed_ = false;
  dynamicFilterNeedsWarmup_ = false;
  dynamicFilterPrimed_ = false;
  dynamicFilterActive_ = false;
  dynamicFilterWarmupFrames_ = 0;
  filterInputFramesProcessed_ = 0;
  upmixMode_ = Upmix::Off;
  effectivelyStereo_ = true;
  multichannelHoldFrames_ = 0;
  av_channel_layout_uninit(&filterInLayout_);
  stereoExtract_.clear();
  if (dtsS32Swr_) swr_free(&dtsS32Swr_);
  if (dualStereoSwr_) swr_free(&dualStereoSwr_);
  if (swr_)       swr_free(&swr_);
  if (dtsFrame_)  av_frame_free(&dtsFrame_);
  if (frame_)     av_frame_free(&frame_);
  if (pkt_)       av_packet_free(&pkt_);
  if (codecCtx_)  avcodec_free_context(&codecCtx_);
  av_channel_layout_uninit(&inLayout_);
  framesPerPacket_ = 0;
  processedFrames_ = 0;
  nextPts_ = 0;
}

bool SpdifEncoder::BuildFilterGraph()
{
  graph_ = avfilter_graph_alloc();
  if (!graph_) return false;

  char inDesc[64] = {0}, outDesc[64] = {0};
  av_channel_layout_describe(&filterInLayout_, inDesc, sizeof inDesc);
  av_channel_layout_describe(&codecCtx_->ch_layout, outDesc, sizeof outDesc);

  const AVFilter* abuffer = avfilter_get_by_name("abuffer");
  const AVFilter* surround = avfilter_get_by_name("surround");
  const AVFilter* aformat = avfilter_get_by_name("aformat");
  const AVFilter* abuffersink = avfilter_get_by_name("abuffersink");
  if (!abuffer || !surround || !aformat || !abuffersink)
  {
    std::fprintf(stderr, "[SpdifEncoder] a required avfilter is missing (surround/aformat/abuffer)\n");
    return false;
  }

  char srcArgs[256];
  std::snprintf(srcArgs, sizeof srcArgs,
                "sample_rate=%d:sample_fmt=%s:channel_layout=%s:time_base=1/%d",
                sampleRate_, av_get_sample_fmt_name(inSampleFmt_), inDesc, sampleRate_);
  char surArgs[256];
  const bool isFront31 = (upmixMode_ == Upmix::FrontStage || upmixMode_ == Upmix::AlwaysFront);
  const bool isFront30 = (upmixMode_ == Upmix::Front30);
  const bool isSub21 = (upmixMode_ == Upmix::StereoSub21);
  if (isFront30)
  {
    std::snprintf(surArgs, sizeof surArgs,
                  "chl_in=%s:chl_out=%s:fc_out=1.0:lfe_out=0.0:bl_out=0:br_out=0:sl_out=0:sr_out=0:bc_out=0:win_size=%d:overlap=0.5",
                  inDesc, outDesc, surroundWindowSize_);
  }
  else if (isFront31 || isSub21)
  {
    std::snprintf(surArgs, sizeof surArgs,
                  "chl_in=%s:chl_out=%s:fc_out=1.0:lfe_out=1.2:lfe_low=140:bl_out=0:br_out=0:sl_out=0:sr_out=0:bc_out=0:win_size=%d:overlap=0.5",
                  inDesc, outDesc, surroundWindowSize_);
  }
  else
  {
    std::snprintf(surArgs, sizeof surArgs,
                  "chl_in=%s:chl_out=%s:fc_out=1.0:lfe_out=1.2:lfe_low=140:win_size=%d:overlap=0.5",
                  inDesc, outDesc, surroundWindowSize_);
  }
  char fmtArgs[256];
  std::snprintf(fmtArgs, sizeof fmtArgs, "sample_fmts=fltp:sample_rates=%d:channel_layouts=%s",
                sampleRate_, outDesc);

  AVFilterContext* surCtx = nullptr;
  AVFilterContext* fmtCtx = nullptr;
  int rc;
  if ((rc = avfilter_graph_create_filter(&fsrc_, abuffer, "in", srcArgs, nullptr, graph_)) < 0)
  { LogAv("create abuffer", rc); return false; }
  if ((rc = avfilter_graph_create_filter(&surCtx, surround, "surround", surArgs, nullptr, graph_)) < 0)
  { LogAv("create surround", rc); return false; }
  if ((rc = avfilter_graph_create_filter(&fmtCtx, aformat, "aformat", fmtArgs, nullptr, graph_)) < 0)
  { LogAv("create aformat", rc); return false; }
  if ((rc = avfilter_graph_create_filter(&fsink_, abuffersink, "out", nullptr, nullptr, graph_)) < 0)
  { LogAv("create abuffersink", rc); return false; }

  if ((rc = avfilter_link(fsrc_, 0, surCtx, 0)) < 0 ||
      (rc = avfilter_link(surCtx, 0, fmtCtx, 0)) < 0 ||
      (rc = avfilter_link(fmtCtx, 0, fsink_, 0)) < 0)
  { LogAv("avfilter_link", rc); return false; }

  if ((rc = avfilter_graph_config(graph_, nullptr)) < 0)
  { LogAv("avfilter_graph_config", rc); return false; }

  fifo_ = av_audio_fifo_alloc(AV_SAMPLE_FMT_FLTP, codecCtx_->ch_layout.nb_channels, sampleRate_);
  filtFrame_ = av_frame_alloc();
  filterInputFrame_ = av_frame_alloc();
  if (!fifo_ || !filtFrame_ || !filterInputFrame_) return false;

  filterInputFrame_->format = inSampleFmt_;
  filterInputFrame_->sample_rate = sampleRate_;
  filterInputFrame_->nb_samples = kPcmChunkFrames;
  rc = av_channel_layout_copy(&filterInputFrame_->ch_layout, &filterInLayout_);
  if (rc < 0) { LogAv("av_channel_layout_copy(filter input)", rc); return false; }
  rc = av_frame_get_buffer(filterInputFrame_, 0);
  if (rc < 0) { LogAv("av_frame_get_buffer(filter input)", rc); return false; }
  filterInputPts_ = 0;

  // Prime the FIFO past the 2048-sample FFT hop of FFmpeg's `surround` filter so
  // both 1536-sample AC3 and 512-sample DTS packets never underrun between FFT hops.
  const int primeTarget = std::max(framesPerPacket_, surroundHopFrames_);
  const int inBytes =
      kPcmChunkFrames * filterInLayout_.nb_channels * av_get_bytes_per_sample(inSampleFmt_);
  std::vector<uint8_t> silence(static_cast<size_t>(inBytes), 0);
  // Keep the same maximum priming budget as the old codec-sized loop, but feed the
  // filter in 128-sample quanta to match the smaller preallocated input frame.
  const int maxPrimeBlocks = 64 * (framesPerPacket_ / kPcmChunkFrames);
  for (int guard = 0; guard < maxPrimeBlocks && av_audio_fifo_size(fifo_) < primeTarget; ++guard)
    if (!FeedFilterFrames(silence.data(), kPcmChunkFrames))
      break;

  const char* modeName = isFront30 ? "3.0 front stage" : (isSub21 ? "2.1 stereo+sub" : (isFront31 ? "3.1 front stage (Center+Sub)" : "surround"));
  std::printf("[SpdifEncoder] %s upmix enabled%s (%s -> %s; window=%d, hop=%d frames / %.2f ms)\n",
              modeName,
              dynamicUpmix_ ? " (dynamic: auto-detect stereo in multichannel)" : "",
              inDesc, outDesc, surroundWindowSize_, surroundHopFrames_,
              1000.0 * surroundHopFrames_ / sampleRate_);
  return true;
}

bool SpdifEncoder::FeedFilterFrames(const uint8_t* in, int inputFrames)
{
  if (!in || inputFrames <= 0 || inputFrames > kPcmChunkFrames ||
      !filterInputFrame_ || !fsrc_ || !fsink_)
    return false;

  const int inBytes =
      inputFrames * filterInLayout_.nb_channels * av_get_bytes_per_sample(inSampleFmt_);
  int rc = av_frame_make_writable(filterInputFrame_);
  if (rc < 0) { LogAv("av_frame_make_writable(filter input)", rc); return false; }
  filterInputFrame_->nb_samples = inputFrames;
  std::memcpy(filterInputFrame_->data[0], in, static_cast<size_t>(inBytes));
  filterInputFrame_->pts = filterInputPts_;

  rc = av_buffersrc_add_frame_flags(fsrc_, filterInputFrame_, AV_BUFFERSRC_FLAG_KEEP_REF);
  if (rc < 0) { LogAv("av_buffersrc_add_frame_flags", rc); return false; }
  filterInputPts_ += inputFrames;
  filterInputFramesProcessed_ += static_cast<uint64_t>(inputFrames);

  for (;;)
  {
    rc = av_buffersink_get_frame(fsink_, filtFrame_);
    if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) break;
    if (rc < 0) { LogAv("av_buffersink_get_frame", rc); return false; }
    const int expected = filtFrame_->nb_samples;
    const int written = av_audio_fifo_write(
        fifo_, reinterpret_cast<void**>(filtFrame_->extended_data), expected);
    av_frame_unref(filtFrame_);
    if (written != expected)
    {
      if (written < 0) LogAv("av_audio_fifo_write", written);
      else std::fprintf(stderr, "[SpdifEncoder] short filter FIFO write (%d/%d)\n", written, expected);
      return false;
    }
  }
  return true;
}

int SpdifEncoder::EncodePacket(const uint8_t* in, uint8_t* outBuf, int outSize)
{
  if (!codecCtx_ || !in || outSize < kMaxBytesPerPacket ||
      framesPerPacket_ <= 0 || (framesPerPacket_ % kPcmChunkFrames) != 0)
    return -1;

  const int bytesPerSample = av_get_bytes_per_sample(inSampleFmt_);
  if (bytesPerSample <= 0 || InChannels() <= 0)
    return -1;
  const size_t inputFrameBytes = static_cast<size_t>(bytesPerSample) * InChannels();

  int encodedBytes = 0;
  for (int offset = 0; offset < framesPerPacket_; offset += kPcmChunkFrames)
  {
    const int n = EncodeChunk(
        in + static_cast<size_t>(offset) * inputFrameBytes,
        kPcmChunkFrames, outBuf, outSize);
    if (n < 0) return n;
    if (n > 0) encodedBytes = n;
  }
  return encodedBytes;
}

int SpdifEncoder::EncodeChunk(const uint8_t* in, int inputFrames,
                              uint8_t* outBuf, int outSize)
{
  if (!codecCtx_ || !in || !chunkFrame_ || !frame_ ||
      inputFrames != kPcmChunkFrames || outSize < kMaxBytesPerPacket)
    return -1;

  bool usedUpmixFilter = false;
  bool haveProcessedChunk = false;
  bool foldDownNativeChannels = false;
  speakerFoldDownActive_ = false;
  speakerLayoutUpmixActive_ = false;

  auto convertDirect = [&](SwrContext* converter) -> bool {
    if (!converter || av_frame_make_writable(chunkFrame_) < 0) return false;
    const uint8_t* inputPlanes[1] = { in };
    const int got = swr_convert(converter, chunkFrame_->extended_data,
                                inputFrames, inputPlanes, inputFrames);
    if (got < 0) { LogAv("swr_convert(chunk)", got); return false; }
    if (got < inputFrames)
    {
      const size_t tailBytes = static_cast<size_t>(inputFrames - got) * sizeof(float);
      for (int ch = 0; ch < codecCtx_->ch_layout.nb_channels; ++ch)
        std::memset(chunkFrame_->extended_data[ch] + static_cast<size_t>(got) * sizeof(float),
                    0, tailBytes);
    }
    return true;
  };

  auto readFilterChunk = [&]() -> bool {
    if (!fifo_ || av_audio_fifo_size(fifo_) < inputFrames) return false;
    if (av_frame_make_writable(chunkFrame_) < 0) return false;
    const int got = av_audio_fifo_read(
        fifo_, reinterpret_cast<void**>(chunkFrame_->extended_data), inputFrames);
    return got == inputFrames;
  };

  if (useFilter_)
  {
    if (!FeedFilterFrames(in, inputFrames)) return -1;
    if (!readFilterChunk()) return 0;
    usedUpmixFilter = true;
    haveProcessedChunk = true;
  }
  else if (steeredUpmixer_ && dynamicUpmix_)
  {
    // Same strict Native 5.1 detector and 250 ms centerless-layout transition
    // as the FFmpeg Native 5.1 mode. Only the stereo upmix calculator differs.
    bool hasDiscreteActivity = false;
    const bool nativeAutoMode =
        timeDomainNative51_ && foldDownCenterToFront_ &&
        inLayout_.nb_channels > 2;
    bool stereoSource = false;

    if (nativeAutoMode)
    {
      constexpr double kNativeEnterRms = 0.0001;  // -80 dBFS
      constexpr double kNativeExitRms = 0.00005;  // -86 dBFS
      constexpr int kQuietReturnMs = 250;
      const double detectionThreshold =
          timeDomainNativeLocked_ ? kNativeExitRms : kNativeEnterRms;
      const bool stereoFrontPairActive = IsEffectivelyStereo(
          in, inputFrames, &hasDiscreteActivity,
          detectionThreshold, false, true);

      if (!timeDomainNativeLocked_)
      {
        if (hasDiscreteActivity)
        {
          timeDomainNativeLocked_ = true;
          timeDomainNativeQuietFrames_ = 0;
        }
      }
      else if (hasDiscreteActivity)
      {
        timeDomainNativeQuietFrames_ = 0;
      }
      else
      {
        timeDomainNativeQuietFrames_ = std::min(
            sampleRate_ * kQuietReturnMs / 1000,
            timeDomainNativeQuietFrames_ + inputFrames);
        if (timeDomainNativeQuietFrames_ >= sampleRate_ * kQuietReturnMs / 1000)
        {
          timeDomainNativeLocked_ = false;
          timeDomainNativeQuietFrames_ = 0;
        }
      }
      stereoSource = !timeDomainNativeLocked_ && stereoFrontPairActive;
    }
    else
    {
      stereoSource = IsEffectivelyStereo(
          in, inputFrames, &hasDiscreteActivity,
          timeDomainNative51_ ? 0.0001 : 0.0005);
    }

    if (!convertDirect(swr_)) return -1;
    if (!stereoSource)
    {
      if (!adaptiveMatrixNativeBypassed_)
      {
        // Drop old decorrelator history when switching back to native 5.1,
        // so no frozen pre-bypass ambience leaks into the next stereo program.
        ResetSteeredUpmixState();
      }
      adaptiveMatrixNativeBypassed_ = (hasDiscreteActivity || inLayout_.nb_channels > 2);
      adaptiveMatrixActive_ = false;
      if (foldDownCenterToFront_)
        foldDownNativeChannels = true;
    }
    else
    {
      adaptiveMatrixNativeBypassed_ = false;
      ApplySelectedSteeredUpmix(chunkFrame_);
      adaptiveMatrixActive_ = true;
    }
    haveProcessedChunk = true;
  }
  else if (ffmpegSurroundNative51_ && dynamicUpmix_)
  {
    // This mode reuses the Native 5.1 detector/routing policy, but sends stereo
    // material through FFmpeg's surround filter instead of ApplyTimeDomainUpmix().
    // Native multichannel blocks continue through the direct conversion path.
    bool hasDiscreteActivity = false;
    const bool nativeAutoMode =
        timeDomainNative51_ && foldDownCenterToFront_ &&
        inLayout_.nb_channels > 2;
    bool stereoSource = false;

    if (nativeAutoMode)
    {
      constexpr double kNativeEnterRms = 0.0001;  // -80 dBFS
      constexpr double kNativeExitRms = 0.00005;  // -86 dBFS
      constexpr int kQuietReturnMs = 250;

      const double detectionThreshold =
          timeDomainNativeLocked_ ? kNativeExitRms : kNativeEnterRms;
      const bool stereoFrontPairActive = IsEffectivelyStereo(
          in, inputFrames, &hasDiscreteActivity,
          detectionThreshold, false, true);

      if (!timeDomainNativeLocked_)
      {
        if (hasDiscreteActivity)
        {
          timeDomainNativeLocked_ = true;
          timeDomainNativeQuietFrames_ = 0;
        }
      }
      else if (hasDiscreteActivity)
      {
        timeDomainNativeQuietFrames_ = 0;
      }
      else
      {
        timeDomainNativeQuietFrames_ = std::min(
            sampleRate_ * kQuietReturnMs / 1000,
            timeDomainNativeQuietFrames_ + inputFrames);
        if (timeDomainNativeQuietFrames_ >= sampleRate_ * kQuietReturnMs / 1000)
        {
          timeDomainNativeLocked_ = false;
          timeDomainNativeQuietFrames_ = 0;
        }
      }
      stereoSource = !timeDomainNativeLocked_ && stereoFrontPairActive;
    }
    else
    {
      stereoSource = IsEffectivelyStereo(
          in, inputFrames, &hasDiscreteActivity,
          timeDomainNative51_ ? 0.0001 : 0.0005);
    }

    if (!stereoSource)
    {
      if (!dynamicFilterBypassed_)
      {
        av_audio_fifo_reset(fifo_);
        dynamicFilterNeedsWarmup_ = true;
        dynamicFilterWarmupFrames_ = surroundHopFrames_;
        dynamicFilterPrimed_ = false;
      }
      dynamicFilterBypassed_ = true;
      dynamicFilterActive_ = false;
      if (foldDownCenterToFront_)
        foldDownNativeChannels = true;
    }
    else
    {
      dynamicFilterBypassed_ = false;
      ExtractStereo(in, stereoExtract_.data(), inputFrames);
      if (!FeedFilterFrames(stereoExtract_.data(), inputFrames)) return -1;

      if (dynamicFilterNeedsWarmup_)
      {
        dynamicFilterWarmupFrames_ = std::max(0, dynamicFilterWarmupFrames_ - inputFrames);
        av_audio_fifo_reset(fifo_);
        dynamicFilterPrimed_ = false;
        if (dynamicFilterWarmupFrames_ == 0) dynamicFilterNeedsWarmup_ = false;
      }
      else
      {
        const int maxActiveFifo = std::max(inputFrames, surroundHopFrames_) + framesPerPacket_;
        const int excess = av_audio_fifo_size(fifo_) - maxActiveFifo;
        if (excess > 0) av_audio_fifo_drain(fifo_, excess);
        if (av_audio_fifo_size(fifo_) >= inputFrames) dynamicFilterPrimed_ = true;
      }
    }

    if (stereoSource && !dynamicFilterBypassed_ && !dynamicFilterNeedsWarmup_ &&
        dynamicFilterPrimed_ && readFilterChunk())
    {
      dynamicFilterActive_ = true;
      usedUpmixFilter = true;
      haveProcessedChunk = true;
    }
    else
    {
      dynamicFilterActive_ = false;
      if (!convertDirect(swr_)) return -1;
      haveProcessedChunk = true;
    }
  }
  else if (dynamicUpmix_)
  {
    bool hasDiscreteActivity = false;
    // Preserve the historical Always behavior (no activity scan) unless a
    // centerless speaker layout is enabled. In 4.1/4.0 mode Always inspects native
    // C/LFE/Surround activity so native channels are preserved before the layout fold-down.
    bool detectedStereo = true;
    if (!alwaysUpmix_ || foldDownCenterToFront_)
      detectedStereo = IsEffectivelyStereo(
          in, inputFrames, &hasDiscreteActivity,
          foldDownCenterToFront_ ? 0.0001 : 0.0005);
    const bool stereoSource = alwaysUpmix_ || detectedStereo;

    // In either centerless layout, Always Surround preserves genuine multichannel
    // sources rather than rebuilding them from FL/FR and losing native channels.
    // It still forces the surround filter for stereo/front-only content.
    const bool preserveNativeForCenterlessLayout = foldDownCenterToFront_ &&
        alwaysUpmix_ && hasDiscreteActivity;
    if ((!alwaysUpmix_ && hasDiscreteActivity) || preserveNativeForCenterlessLayout)
    {
      if (!dynamicFilterBypassed_)
      {
        av_audio_fifo_reset(fifo_);
        dynamicFilterNeedsWarmup_ = true;
        dynamicFilterWarmupFrames_ = surroundHopFrames_;
        dynamicFilterPrimed_ = false;
      }
      dynamicFilterBypassed_ = true;
      dynamicFilterActive_ = false;
      if (foldDownCenterToFront_)
        foldDownNativeChannels = true;
    }
    else
    {
      dynamicFilterBypassed_ = false;
      ExtractStereo(in, stereoExtract_.data(), inputFrames);
      if (!FeedFilterFrames(stereoExtract_.data(), inputFrames)) return -1;

      if (dynamicFilterNeedsWarmup_)
      {
        dynamicFilterWarmupFrames_ = std::max(0, dynamicFilterWarmupFrames_ - inputFrames);
        av_audio_fifo_reset(fifo_);
        dynamicFilterPrimed_ = false;
        if (dynamicFilterWarmupFrames_ == 0) dynamicFilterNeedsWarmup_ = false;
      }
      else
      {
        const int maxActiveFifo = std::max(inputFrames, surroundHopFrames_) + framesPerPacket_;
        const int excess = av_audio_fifo_size(fifo_) - maxActiveFifo;
        if (excess > 0) av_audio_fifo_drain(fifo_, excess);
        if (av_audio_fifo_size(fifo_) >= inputFrames) dynamicFilterPrimed_ = true;
      }
    }

    if (stereoSource && !dynamicFilterBypassed_ && !dynamicFilterNeedsWarmup_ &&
        dynamicFilterPrimed_ && readFilterChunk())
    {
      dynamicFilterActive_ = true;
      usedUpmixFilter = true;
      haveProcessedChunk = true;
    }
    else
    {
      dynamicFilterActive_ = false;
      if (!convertDirect(swr_)) return -1;
      haveProcessedChunk = true;
    }
  }
  else if (steeredUpmixer_)
  {
    if (!convertDirect(swr_)) return -1;
    adaptiveMatrixNativeBypassed_ = false;
    ApplySelectedSteeredUpmix(chunkFrame_);
    adaptiveMatrixActive_ = true;
    haveProcessedChunk = true;
  }
  else if (timeDomain_)
  {
    if (!convertDirect(swr_)) return -1;

    // In centerless + Native 5.1 mode, require sustained, meaningful discrete-channel
    // activity before switching away from stereo matrix-upmix:
    //   - enter native after 40 ms continuously above -66 dBFS discrete RMS;
    //   - remain native while discrete audio is above -72 dBFS;
    //   - return to stereo matrix after 250 ms of continuous quiet.
    // This rejects brief channel leakage/transients while preserving real 5.1 material.
    // The native branch folds the missing Center into FL/FR; 4.0 additionally folds LFE.
    // Native SL/SR always pass through untouched.
    const bool nativeAutoMode =
        timeDomainNative51_ && foldDownCenterToFront_ &&
        inLayout_.nb_channels > 2;
    bool stereoSource = (inLayout_.nb_channels <= 2);
    if (nativeAutoMode)
    {
      // Reject low-level channel leakage and brief transients before selecting native 5.1.
      // The RMS is averaged across all non-front channels (Center, LFE, and surrounds).
      constexpr double kNativeEnterRms = 0.0005;  // -66 dBFS
      constexpr double kNativeExitRms = 0.00025;  // -72 dBFS
      constexpr int kNativeEnterMs = 40;          // sustained activity required to enter native mode
      constexpr int kQuietReturnMs = 250;

      bool hasDiscreteActivity = false;
      const double detectionThreshold =
          timeDomainNativeLocked_ ? kNativeExitRms : kNativeEnterRms;
      // Do not treat an isolated FL-only or FR-only signal (for example, the
      // Windows per-speaker test tone) as stereo program material. Matrix
      // difference decoding would otherwise send that single front channel
      // into both physical rear speakers.
      bool stereoFrontPairActive = false;
      IsEffectivelyStereo(in, inputFrames, &hasDiscreteActivity,
                          detectionThreshold, false, true, &stereoFrontPairActive);

      if (!timeDomainNativeLocked_)
      {
        if (hasDiscreteActivity)
        {
          timeDomainNativeEnterFrames_ = std::min(
              sampleRate_ * kNativeEnterMs / 1000,
              timeDomainNativeEnterFrames_ + inputFrames);
          if (timeDomainNativeEnterFrames_ >= sampleRate_ * kNativeEnterMs / 1000)
          {
            timeDomainNativeLocked_ = true;
            timeDomainNativeEnterFrames_ = 0;
            timeDomainNativeQuietFrames_ = 0;
          }
        }
        else
        {
          // Entry requires uninterrupted above-threshold activity. A brief click,
          // crosstalk burst, or isolated channel transient cannot latch native mode.
          timeDomainNativeEnterFrames_ = 0;
        }
      }
      else if (hasDiscreteActivity)
      {
        timeDomainNativeQuietFrames_ = 0;
      }
      else
      {
        timeDomainNativeQuietFrames_ = std::min(
            sampleRate_ * kQuietReturnMs / 1000,
            timeDomainNativeQuietFrames_ + inputFrames);
        if (timeDomainNativeQuietFrames_ >= sampleRate_ * kQuietReturnMs / 1000)
        {
          timeDomainNativeLocked_ = false;
          timeDomainNativeQuietFrames_ = 0;
        }
      }
      // Keep the matrix route active during the 40 ms entry debounce when both
      // front channels are present. A single detected rear burst must not bypass
      // the debounce and immediately switch the encoder into native routing.
      stereoSource = !timeDomainNativeLocked_ && stereoFrontPairActive;
    }
    else if (!stereoSource)
    {
      const double nativeProtectionThreshold = timeDomainNative51_ ? 0.0001 : 0.0005;
      stereoSource = IsEffectivelyStereo(in, inputFrames, nullptr,
                                         nativeProtectionThreshold);
    }

    timeDomainMatrixDetected_ = true;
    timeDomainMatrixApplied_ = stereoSource;
    if (stereoSource)
    {
      ApplyTimeDomainUpmix(chunkFrame_);
      // Center is not a physical speaker in either 4.1 or 4.0, so suppress
      // the synthetic matrix Center. Retain generated LFE in 4.1; suppress it
      // only in 4.0, where there is no Subwoofer.
      if (foldDownCenterToFront_ && codecCtx_->ch_layout.nb_channels >= 6)
      {
        std::fill_n(reinterpret_cast<float*>(chunkFrame_->extended_data[2]), inputFrames, 0.0f);
        if (foldDownLfeToFront_)
          std::fill_n(reinterpret_cast<float*>(chunkFrame_->extended_data[3]), inputFrames, 0.0f);
        speakerLayoutUpmixActive_ = true;
      }
    }
    else if (foldDownCenterToFront_)
    {
      // Native 5.1: fold the missing Center into both fronts; 4.0 additionally
      // folds LFE. Native LFE (4.1) and SL/SR remain intact.
      foldDownNativeChannels = true;
    }
    haveProcessedChunk = true;
  }
  else if (dualStereoSwr_)
  {
    if (av_frame_make_writable(chunkFrame_) < 0) return -1;
    const uint8_t* inputPlanes[1] = { in };
    uint8_t* stereoPlanes[2] = {
      chunkFrame_->extended_data[0], chunkFrame_->extended_data[1]
    };
    const int got = swr_convert(dualStereoSwr_, stereoPlanes, inputFrames,
                                inputPlanes, inputFrames);
    if (got < 0) { LogAv("swr_convert(DualStereo chunk)", got); return -1; }

    float* fl  = reinterpret_cast<float*>(chunkFrame_->extended_data[0]);
    float* fr  = reinterpret_cast<float*>(chunkFrame_->extended_data[1]);
    float* fc  = reinterpret_cast<float*>(chunkFrame_->extended_data[2]);
    float* lfe = reinterpret_cast<float*>(chunkFrame_->extended_data[3]);
    float* sl  = reinterpret_cast<float*>(chunkFrame_->extended_data[4]);
    float* sr  = reinterpret_cast<float*>(chunkFrame_->extended_data[5]);
    if (!fl || !fr || !fc || !lfe || !sl || !sr) return -1;
    const size_t convertedBytes = static_cast<size_t>(got) * sizeof(float);
    std::memcpy(sl, fl, convertedBytes);
    std::memcpy(sr, fr, convertedBytes);
    if (got < inputFrames)
    {
      const size_t tailBytes = static_cast<size_t>(inputFrames - got) * sizeof(float);
      std::memset(fl + got, 0, tailBytes);
      std::memset(fr + got, 0, tailBytes);
      std::memset(sl + got, 0, tailBytes);
      std::memset(sr + got, 0, tailBytes);
    }
    std::memset(fc, 0, static_cast<size_t>(inputFrames) * sizeof(float));
    std::memset(lfe, 0, static_cast<size_t>(inputFrames) * sizeof(float));
    haveProcessedChunk = true;
  }
  else
  {
    if (!convertDirect(swr_)) return -1;
    const bool stereoSource = dualStereo_ && IsEffectivelyStereo(in, inputFrames);
    if (stereoSource && codecCtx_->ch_layout.nb_channels >= 6)
    {
      float* fl  = reinterpret_cast<float*>(chunkFrame_->extended_data[0]);
      float* fr  = reinterpret_cast<float*>(chunkFrame_->extended_data[1]);
      float* fc  = reinterpret_cast<float*>(chunkFrame_->extended_data[2]);
      float* lfe = reinterpret_cast<float*>(chunkFrame_->extended_data[3]);
      float* sl  = reinterpret_cast<float*>(chunkFrame_->extended_data[4]);
      float* sr  = reinterpret_cast<float*>(chunkFrame_->extended_data[5]);
      if (!fl || !fr || !fc || !lfe || !sl || !sr) return -1;
      const size_t bytes = static_cast<size_t>(inputFrames) * sizeof(float);
      std::memcpy(sl, fl, bytes);
      std::memcpy(sr, fr, bytes);
      std::memset(fc, 0, bytes);
      std::memset(lfe, 0, bytes);
      if (foldDownCenterToFront_)
        speakerLayoutUpmixActive_ = true;
    }
    else if (foldDownCenterToFront_)
    {
      foldDownNativeChannels = true;
    }
    haveProcessedChunk = true;
  }

  if (!haveProcessedChunk) return 0;

  if (foldDownNativeChannels)
    ApplySpeakerLayoutFoldDown(chunkFrame_);

  if (usedUpmixFilter && codecCtx_->ch_layout.nb_channels >= 6)
  {
    if (upmixMode_ == Upmix::FrontStage || upmixMode_ == Upmix::AlwaysFront)
    {
      for (int ch : { 4, 5 })
      {
        float* s = reinterpret_cast<float*>(chunkFrame_->extended_data[ch]);
        if (s) std::fill_n(s, inputFrames, 0.0f);
      }
    }
    else if (upmixMode_ == Upmix::Front30)
    {
      for (int ch : { 3, 4, 5 })
      {
        float* s = reinterpret_cast<float*>(chunkFrame_->extended_data[ch]);
        if (s) std::fill_n(s, inputFrames, 0.0f);
      }
    }
    else if (upmixMode_ == Upmix::StereoSub21)
    {
      float* fl = reinterpret_cast<float*>(chunkFrame_->extended_data[0]);
      float* fr = reinterpret_cast<float*>(chunkFrame_->extended_data[1]);
      float* fc = reinterpret_cast<float*>(chunkFrame_->extended_data[2]);
      if (fl && fr && fc)
        for (int i = 0; i < inputFrames; ++i)
        {
          fl[i] += 0.70710678f * fc[i];
          fr[i] += 0.70710678f * fc[i];
        }
      for (int ch : { 2, 4, 5 })
      {
        float* s = reinterpret_cast<float*>(chunkFrame_->extended_data[ch]);
        if (s) std::fill_n(s, inputFrames, 0.0f);
      }
    }
  }

  // FFT-based Dynamic/Always Surround creates Center and LFE while constructing 5.1.
  // Centerless layouts omit synthetic Center. 4.1 retains generated LFE, while 4.0
  // omits it as well (the original stereo remains intact in FL/FR).
  if ((usedUpmixFilter || (steeredUpmixer_ && adaptiveMatrixActive_)) &&
      foldDownCenterToFront_ && codecCtx_->ch_layout.nb_channels >= 6)
  {
    std::fill_n(reinterpret_cast<float*>(chunkFrame_->extended_data[2]), inputFrames, 0.0f);
    if (foldDownLfeToFront_)
      std::fill_n(reinterpret_cast<float*>(chunkFrame_->extended_data[3]), inputFrames, 0.0f);
    speakerLayoutUpmixActive_ = true;
  }

  ApplyChannelGainsAndComputeLevels(chunkFrame_);

  if (processedFrames_ < 0 || processedFrames_ + inputFrames > framesPerPacket_)
    return -1;
  if (processedFrames_ == 0 && av_frame_make_writable(frame_) < 0)
    return -1;

  const size_t sampleBytes = static_cast<size_t>(inputFrames) * sizeof(float);
  const size_t dstOffsetBytes = static_cast<size_t>(processedFrames_) * sizeof(float);
  const int outputChannels = codecCtx_->ch_layout.nb_channels;
  for (int ch = 0; ch < outputChannels; ++ch)
  {
    std::memcpy(frame_->extended_data[ch] + dstOffsetBytes,
                chunkFrame_->extended_data[ch], sampleBytes);
  }

  processedFrames_ += inputFrames;
  if (processedFrames_ < framesPerPacket_)
    return 0;
  if (processedFrames_ != framesPerPacket_)
    return -1;

  frame_->nb_samples = framesPerPacket_;
  frame_->pts = nextPts_;
  nextPts_ += framesPerPacket_;
  processedFrames_ = 0;
  return EncodeFrameToBurst(outBuf, outSize);
}

int SpdifEncoder::EncodeFrameToBurst(uint8_t* outBuf, int outSize)
{
  AVFrame* encodeFrame = frame_;
  if (useDts_)
  {
    if (av_frame_make_writable(dtsFrame_) < 0)
      return -1;

    const uint8_t* inData[AV_NUM_DATA_POINTERS] = {};
    for (int ch = 0; ch < codecCtx_->ch_layout.nb_channels; ++ch)
      inData[ch] = frame_->extended_data[ch];

    const int converted = swr_convert(dtsS32Swr_, dtsFrame_->data,
                                      dtsFrame_->nb_samples, inData, frame_->nb_samples);
    if (converted < 0)
    {
      LogAv("swr_convert(DTS)", converted);
      return -1;
    }
    if (converted != framesPerPacket_)
    {
      std::fprintf(stderr, "[SpdifEncoder] unexpected DTS sample count: %d\n", converted);
      return -1;
    }
    dtsFrame_->pts = frame_->pts;
    encodeFrame = dtsFrame_;
  }

  int rc = avcodec_send_frame(codecCtx_, encodeFrame);
  if (rc < 0) { LogAv("avcodec_send_frame", rc); return -1; }

  rc = avcodec_receive_packet(codecCtx_, pkt_);
  if (rc == AVERROR(EAGAIN))
    return 0;
  if (rc < 0) { LogAv("avcodec_receive_packet", rc); return -1; }

  pkt_->stream_index = 0;
  writeDst_ = outBuf;
  writeCap_ = outSize;
  writeLen_ = 0;

  rc = av_write_frame(muxer_, pkt_);
  av_packet_unref(pkt_);
  if (rc < 0) { LogAv("av_write_frame(spdif)", rc); return -1; }
  avio_flush(muxer_->pb);

  int n = writeLen_;
  writeDst_ = nullptr;
  writeCap_ = 0;
  writeLen_ = 0;
  return n;
}

int SpdifEncoder::WritePacketThunk(void* opaque, const uint8_t* buf, int buf_size)
{
  return static_cast<SpdifEncoder*>(opaque)->OnWritePacket(buf, buf_size);
}

bool SpdifEncoder::IsEffectivelyStereo(const uint8_t* in, int inputFrames,
                                       bool* hasDiscreteActivity,
                                       double discreteRmsThreshold,
                                       bool applyNativeHold,
                                       bool requireBothFrontChannels,
                                       bool* bothFrontChannelsActive) const
{
  if (hasDiscreteActivity)
    *hasDiscreteActivity = false;
  if (bothFrontChannelsActive)
    *bothFrontChannelsActive = false;
  const int ch = inLayout_.nb_channels;
  if (ch <= 2)
    return true;
  if (!in || inputFrames <= 0)
    return true;

  // On a 5.1 / 7.1 endpoint, stereo applications (music players, browsers, Discord, stereo games)
  // only populate Front Left (ch 0) and Front Right (ch 1); Windows leaves all discrete
  // non-stereo channels (Center = ch 2, LFE = ch 3, Surrounds = ch 4..ch-1) at digital zero.
  // If ANY discrete multichannel channel (Center, LFE, or Rear/Side Surrounds, c >= 2) carries
  // signal above the selected RMS threshold, the source is treated as native 5.1/7.1 and
  // passed through untouched. The strict Time-domain mode supplies a lower -80 dBFS threshold.
  double discreteSumSq = 0.0;
  double frontSumSq = 0.0;
  double leftFrontSumSq = 0.0;
  double rightFrontSumSq = 0.0;
  const int discreteChannels = ch - 2;

  if (inSampleFmt_ == AV_SAMPLE_FMT_FLT)
  {
    const float* f = reinterpret_cast<const float*>(in);
    for (int i = 0; i < inputFrames; ++i)
    {
      const double fl = f[i * ch + 0];
      const double fr = f[i * ch + 1];
      leftFrontSumSq += fl * fl;
      rightFrontSumSq += fr * fr;
      frontSumSq += fl * fl + fr * fr;
      for (int c = 2; c < ch; ++c)
      {
        const double v = f[i * ch + c];
        discreteSumSq += v * v;
      }
    }
  }
  else if (inSampleFmt_ == AV_SAMPLE_FMT_S16)
  {
    const int16_t* s = reinterpret_cast<const int16_t*>(in);
    for (int i = 0; i < inputFrames; ++i)
    {
      const double fl = s[i * ch + 0] / 32768.0;
      const double fr = s[i * ch + 1] / 32768.0;
      leftFrontSumSq += fl * fl;
      rightFrontSumSq += fr * fr;
      frontSumSq += fl * fl + fr * fr;
      for (int c = 2; c < ch; ++c)
      {
        const double v = s[i * ch + c] / 32768.0;
        discreteSumSq += v * v;
      }
    }
  }
  else if (inSampleFmt_ == AV_SAMPLE_FMT_S32)
  {
    const int32_t* s = reinterpret_cast<const int32_t*>(in);
    for (int i = 0; i < inputFrames; ++i)
    {
      const double fl = s[i * ch + 0] / 2147483648.0;
      const double fr = s[i * ch + 1] / 2147483648.0;
      leftFrontSumSq += fl * fl;
      rightFrontSumSq += fr * fr;
      frontSumSq += fl * fl + fr * fr;
      for (int c = 2; c < ch; ++c)
      {
        const double v = s[i * ch + c] / 2147483648.0;
        discreteSumSq += v * v;
      }
    }
  }

  const double discreteRms = std::sqrt(discreteSumSq / (inputFrames * discreteChannels));
  const double frontRms = std::sqrt(frontSumSq / (inputFrames * 2));
  constexpr double kFrontActivityThreshold = 0.0005; // ~ -66 dBFS
  const double leftFrontRms = std::sqrt(leftFrontSumSq / inputFrames);
  const double rightFrontRms = std::sqrt(rightFrontSumSq / inputFrames);
  const bool frontPairActive =
      leftFrontRms >= kFrontActivityThreshold &&
      rightFrontRms >= kFrontActivityThreshold;
  if (bothFrontChannelsActive)
    *bothFrontChannelsActive = frontPairActive;
  const bool discreteActive = discreteRms >= std::max(0.0, discreteRmsThreshold);
  if (hasDiscreteActivity)
    *hasDiscreteActivity = discreteActive;

  if (discreteActive)
  {
    // Active Center, LFE, or Surround audio detected -> native 5.1 passthrough.
    // Hold native 5.1 mode for ~3 seconds of active front-only audio so brief front-only moments
    // in a 5.1 movie, game, or speaker test never flip back into the stereo upmixer.
    if (applyNativeHold)
      multichannelHoldFrames_ = sampleRate_ * 3;
    effectivelyStereo_ = false;
    return false;
  }

  if (requireBothFrontChannels && !frontPairActive)
  {
    effectivelyStereo_ = false;
    return false;
  }

  if (!applyNativeHold)
  {
    effectivelyStereo_ = true;
    return true;
  }

  if (multichannelHoldFrames_ > 0)
  {
    if (frontRms >= kFrontActivityThreshold)
      multichannelHoldFrames_ = std::max(0, multichannelHoldFrames_ - inputFrames);
    if (multichannelHoldFrames_ > 0)
    {
      effectivelyStereo_ = false;
      return false;
    }
  }

  effectivelyStereo_ = true;
  return true; // Only FL/FR carry audio -> Upmix to 5.1/3.1!
}

void SpdifEncoder::ExtractStereo(const uint8_t* in, uint8_t* out, int inputFrames) const
{
  const int ch = inLayout_.nb_channels;
  const int bps = av_get_bytes_per_sample(inSampleFmt_);
  const int inStride = ch * bps;
  const int outStride = 2 * bps;
  for (int i = 0; i < inputFrames; ++i)
    std::memcpy(out + i * outStride, in + i * inStride, static_cast<size_t>(outStride));
}

int SpdifEncoder::OnWritePacket(const uint8_t* buf, int buf_size)
{
  int n = buf_size;
  if (writeLen_ + n > writeCap_)
    n = writeCap_ - writeLen_;
  if (n > 0)
  {
    std::memcpy(writeDst_ + writeLen_, buf, static_cast<size_t>(n));
    writeLen_ += n;
  }
  return buf_size;
}
