// SpdifEncoder.h
//
// Real-time PCM -> AC3 (Dolby Digital) or DTS Core -> IEC 61937 (S/PDIF) burst encoder.
//
// Ported from SoundPusher's SPDIFAudioEncoder (MIT, Daniel Vollmer) and Kodi's
// CAEEncoderFFmpeg (GPL), modernized for FFmpeg 7.x / 8.x:
//   - new AVChannelLayout API (instead of the removed channel_layout/channels fields)
//   - avcodec_send_frame / avcodec_receive_packet (instead of codec->encode2)
//   - swr_alloc_set_opts2
//
// Design (from SoundPusher): swresample converts/downmixes the interleaved input to the
// encoder's required format; libavcodec encodes one packet; libavformat's "spdif" muxer
// wraps it into an IEC 61937 burst via a custom AVIO write callback.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
}

class SpdifEncoder
{
public:
  enum class Codec { AC3, DTS };

  // State reported by the live stream diagnostics panel.
  enum class FilterStatus : uint32_t
  {
    Disabled = 0,
    StereoUpmix = 1,
    DynamicStereo = 2,
    Warming = 3,
    NativeBypass = 4,
    HoldPrewarm = 5,
    TimeDomainWaiting = 6,
    TimeDomainMatrix = 7,
    TimeDomainNativeBypass = 8,
    SpeakerLayoutCenterFoldDown = 9,
    SpeakerLayoutCenterlessUpmix = 10,
    FfmpegSurroundStereo = 11,
    FfmpegSurroundDynamicStereo = 12,
    FfmpegSurroundWarming = 13,
    FfmpegSurroundNativeBypass = 14,
    AdaptiveSurroundStereo = 15,
    AdaptiveSurroundDynamicStereo = 16,
    AdaptiveSurroundNativeBypass = 17,
    DsuSurroundStereo = 18,
    DsuSurroundDynamicStereo = 19,
    DsuSurroundNativeBypass = 20,
    AuroMaticStereo = 21,
    AuroMaticDynamicStereo = 22,
    AuroMaticNativeBypass = 23,
    ProLogic2Stereo = 24,
    ProLogic2DynamicStereo = 25,
    ProLogic2NativeBypass = 26,
  };

  static constexpr int kSurroundFilterHopFrames = 2048;
  // Input-side DSP quantum. AC-3/DTS codec frame sizes remain unchanged.

  SpdifEncoder();
  ~SpdifEncoder();
  SpdifEncoder(const SpdifEncoder&) = delete;
  SpdifEncoder& operator=(const SpdifEncoder&) = delete;

  // Stereo->5.1 upmix mode.
  // - Off: swr default rematrix (front channels only)
  // - Surround: auto-detects non-surround sources and upmixes to all 5.1 speakers (Center + Sub + Rears)
  // - FrontStage: auto-detects non-surround sources and upmixes to 3.1 (Center + Sub/LFE), keeping rears silent
  // - Front30: auto-detects non-surround sources and upmixes to 3.0 (Center + Front L/R, no Sub/Rears)
  // - StereoSub21: auto-detects non-surround sources and upmixes to 2.1 (Front L/R + Sub/LFE, Center & rears silent)
  // - Always: forces 5.1 surround upmixing unconditionally on all inputs
  // - AlwaysFront: forces 3.1 upmixing (Center + Sub/LFE) unconditionally on all inputs
  // - DualStereo: copies FL->SL and FR->SR for stereo content; native multichannel passes through.
  // - 4.1 layout folds native Center 50% into both fronts while preserving native LFE.
  // - 4.0 layout folds both native Center and LFE 50% into both fronts.
  //   In 4.1/4.0, TimeDomainNative51 requires 40 ms of continuous discrete-channel RMS
  //   >= -66 dBFS to enter native routing; it remains native above -72 dBFS and returns
  //   to matrix after 250 ms of quiet. Native SL/SR are never modified once selected.
  enum class Upmix
  {
    Off,
    Surround,     // Dynamic 5.1 (FL+FR+FC+LFE+SL+SR)
    FrontStage,   // Dynamic 3.1 (FL+FR+FC+LFE, rears silent)
    Front30,      // Dynamic 3.0 (FL+FR+FC, LFE & rears silent)
    StereoSub21,  // Dynamic 2.1 (FL+FR+LFE, Center & rears silent)
    Always,       // Forced 5.1 on all audio
    AlwaysFront,  // Forced 3.1 on all audio
    DualStereo,   // Direct stereo copy: FL->SL, FR->SR; Center/LFE silent; native 5.1 untouched
    TimeDomain,   // Center/difference-rear + one-pole LFE; auto-detects stereo in multichannel input
    TimeDomainNative51, // Matrix + native 5.1 protection with a 250 ms native-to-stereo quiet hold
    FfmpegSurroundNative51, // FFmpeg surround filter + the same native-channel protection/routing
    AdaptiveMatrixNative51, // Legacy three-band adaptive matrix + native 5.1 protection
    DsuNative51,             // DSU-inspired perceptual multiband steering + native 5.1 protection
    AuroMaticNative51,       // Auro-Matic-inspired adaptive early-reflection field + native 5.1 protection
    ProLogic2Native51,       // Pro Logic II-style adaptive directional matrix + native 5.1 protection
  };

  struct Params
  {
    Codec codec = Codec::AC3;
    int sampleRate = 48000;                         // AC3: 48000 / 44100 / 32000; DTS: 48000
    int64_t bitRate = 640000;                       // AC3-over-optical maximum
    int64_t dtsBitRate = 1536000;                   // DTS: 1536000 (full-rate) or 768000 (half-rate)
    AVSampleFormat inSampleFmt = AV_SAMPLE_FMT_FLT; // interleaved input from WASAPI/WAV
    AVChannelLayout inLayout{};                     // caller-owned; copied in Init().
                                                    // Any layout; downmixed to 5.1 by swr.
    Upmix upmix = Upmix::Off;                       // stereo->5.1 upmix mode
    bool foldDownCenterToFront = false;             // Centerless layouts: add 50% of native Center to each FL/FR
    bool foldDownLfeToFront = false;                 // 4.0 only: additionally add 50% of native LFE to each FL/FR
    int surroundWindowSize = 4096;                  // FFmpeg surround FFT window (1024 for Extreme)
  };

  // Open the encoder. Returns false (and logs to stderr) on failure.
  bool Init(const Params& p);
  // Per-output-channel trim. Values are clamped to -60..0 dB; -60 dB is digital mute.
  void SetChannelGainsDb(const std::array<float, 6>& gainsDb);
  void Close();
  bool IsOpen() const { return codecCtx_ != nullptr; }

  // Thread-safe access to latest output frame peak and RMS levels (0.0 .. 1.0)
  void GetChannelLevels(float outPeaks[6], float outRms[6]) const;

  // Input sample-frames consumed per EncodePacket() call (AC3 == 1536, DTS == 512).
  int FramesPerPacket() const { return framesPerPacket_; }
  // Channels expected in the interleaved input (== inLayout.nb_channels).
  int InChannels() const { return inLayout_.nb_channels; }

  FilterStatus GetFilterStatus() const;
  uint32_t FilterFifoFrames() const;
  uint32_t FilterFifoTargetFrames() const;
  uint32_t FilterHopFrames() const;
  uint64_t FilterProcessedFrames() const { return filterInputFramesProcessed_; }

  // An IEC 61937 AC3 burst is 6144 bytes; DTS burst is 2048 bytes.
  static constexpr int kMaxBytesPerPacket = 6144;

  static constexpr int kPcmChunkFrames = 128;

  // Encode exactly FramesPerPacket() interleaved input frames into one IEC 61937 burst.
  //   in      : FramesPerPacket() * InChannels() samples in Params::inSampleFmt
  //   outBuf  : destination for the S/PDIF burst
  //   outSize : capacity of outBuf (must be >= kMaxBytesPerPacket)
  // Returns bytes written, 0 if the encoder produced no packet, <0 on error.
  int EncodePacket(const uint8_t* in, uint8_t* outBuf, int outSize);
  // Process one 256-sample PCM block. Returns 0 until a full codec frame is ready.
  int EncodeChunk(const uint8_t* in, int inputFrames, uint8_t* outBuf, int outSize);

private:
  // FFmpeg >= 6.1 AVIO write callback signature uses const uint8_t*.
  static int WritePacketThunk(void* opaque, const uint8_t* buf, int buf_size);
  int OnWritePacket(const uint8_t* buf, int buf_size);

  bool BuildFilterGraph();              // surround-upmix path
  bool FeedFilterFrames(const uint8_t* in, int inputFrames);
  int  EncodeFrameToBurst(uint8_t* outBuf, int outSize);
  void ApplyChannelGainsAndComputeLevels(AVFrame* target);
  void ApplyTimeDomainUpmix(AVFrame* target);
  void ApplyAdaptiveMatrixUpmix(AVFrame* target);
  void ApplyDsuUpmix(AVFrame* target);
  void ApplyAuroMaticUpmix(AVFrame* target);
  void ApplyProLogic2Upmix(AVFrame* target);
  void ApplySelectedSteeredUpmix(AVFrame* target);
  void ResetSteeredUpmixState();
  void ApplySpeakerLayoutFoldDown(AVFrame* target);

  struct DelayBuffer
  {
    std::array<float, 4096> samples{};
    std::size_t position = 0;

    void Push(float sample)
    {
      samples[position] = sample;
      position = (position + 1) % samples.size();
    }

    float Read(std::size_t delayFrames) const
    {
      const std::size_t delay = std::clamp<std::size_t>(delayFrames, 1, samples.size() - 1);
      return samples[(position + samples.size() - delay) % samples.size()];
    }

    void Reset()
    {
      samples.fill(0.0f);
      position = 0;
    }
  };

  struct AllPassDelay
  {
    std::array<float, 257> input{};
    std::array<float, 257> output{};
    std::size_t position = 0;
    std::size_t delay = 53;
    float coefficient = 0.60f;

    float Process(float sample)
    {
      const std::size_t read = (position + input.size() - delay) % input.size();
      const float result = -coefficient * sample + input[read] +
                           coefficient * output[read];
      input[position] = sample;
      output[position] = result;
      position = (position + 1) % input.size();
      return result;
    }

    void Reset()
    {
      input.fill(0.0f);
      output.fill(0.0f);
      position = 0;
    }
  };

  // Dynamic upmix helpers: detect stereo content in a multichannel stream and extract FL+FR.
  // applyNativeHold=false performs only the current-block activity measurement; the
  // TimeDomainNative51 4.0 route applies its own 250 ms hysteresis/return timer.
  bool IsEffectivelyStereo(const uint8_t* in, int inputFrames,
                           bool* hasDiscreteActivity = nullptr,
                           double discreteRmsThreshold = 0.0005,
                           bool applyNativeHold = true,
                           bool requireBothFrontChannels = false,
                           bool* bothFrontChannelsActive = nullptr) const;
  void ExtractStereo(const uint8_t* in, uint8_t* out, int inputFrames) const;

  mutable std::array<std::atomic<float>, 6> peakLevels_{};
  mutable std::array<std::atomic<float>, 6> rmsLevels_{};

  AVCodecContext*  codecCtx_ = nullptr;
  AVFormatContext* muxer_    = nullptr;
  SwrContext*      swr_      = nullptr;
  SwrContext*      dualStereoSwr_ = nullptr; // two-channel conversion fast path for Dual Stereo Copy
  SwrContext*      dtsS32Swr_ = nullptr; // FLTP to packed S32 for DTS
  AVFrame*         frame_    = nullptr;  // complete codec-sized planar-float frame
  AVFrame*         chunkFrame_ = nullptr; // one 128-sample DSP work frame
  int              processedFrames_ = 0; // frames accumulated in frame_ for the next codec packet
  AVFrame*         dtsFrame_  = nullptr;  // packed S32 frame for the DTS encoder
  AVPacket*        pkt_      = nullptr;

  // surround-upmix pipeline (used when upmix == Surround and input is <= 2ch)
  bool             useFilter_ = false;
  bool             useDts_ = false;
  bool             timeDomain_ = false;
  bool             timeDomainNative51_ = false; // strict native-channel detection
  bool             ffmpegSurroundNative51_ = false; // FFmpeg surround filter with Native 5.1 routing
  bool             adaptiveMatrixNative51_ = false; // Legacy three-band adaptive matrix
  bool             dsuNative51_ = false;
  bool             auroMaticNative51_ = false;
  bool             proLogic2Native51_ = false;
  bool             steeredUpmixer_ = false; // Any low-latency custom matrix/ambience upmixer
  bool             adaptiveMatrixActive_ = false;
  bool             adaptiveMatrixNativeBypassed_ = false;
  bool             timeDomainNativeLocked_ = false; // current native route in 4.1/4.0 TimeDomainNative51
  int              timeDomainNativeEnterFrames_ = 0; // sustained above-threshold frames required to enter native
  int              timeDomainNativeQuietFrames_ = 0; // continuous quiet frames before returning to matrix
  bool             timeDomainMatrixDetected_ = false;
  bool             timeDomainMatrixApplied_ = false;
  bool             foldDownCenterToFront_ = false;
  bool             foldDownLfeToFront_ = false;
  bool             speakerFoldDownActive_ = false;
  bool             speakerLayoutUpmixActive_ = false;
  float            lfeFilterState_ = 0.0f;
  float            adaptiveLowL_ = 0.0f;
  float            adaptiveLowR_ = 0.0f;
  float            adaptiveUpperL_ = 0.0f;
  float            adaptiveUpperR_ = 0.0f;
  float            adaptiveLfeState_ = 0.0f;
  std::array<float, 3> adaptiveEnergyL_{};
  std::array<float, 3> adaptiveEnergyR_{};
  std::array<float, 3> adaptiveCross_{};
  std::array<float, 3> adaptiveMidEnergy_{};
  std::array<float, 3> adaptiveSideEnergy_{};
  std::array<float, 3> adaptiveSteer_{};
  std::array<AllPassDelay, 4> adaptiveDiffusers_{};

  // DSU-inspired perceptual filterbank: eight logarithmically spaced crossovers
  // create nine independently steered bands. Each band has its own power/correlation
  // history, transient envelope and steering gain.
  std::array<float, 8> dsuLowL_{};
  std::array<float, 8> dsuLowR_{};
  std::array<float, 9> dsuEnergyL_{};
  std::array<float, 9> dsuEnergyR_{};
  std::array<float, 9> dsuCross_{};
  std::array<float, 9> dsuMidEnergy_{};
  std::array<float, 9> dsuSideEnergy_{};
  std::array<float, 9> dsuSteer_{};
  std::array<float, 9> dsuTransient_{};
  float dsuLfeState_ = 0.0f;
  std::array<AllPassDelay, 4> dsuDiffusers_{};

  // Auro-Matic-inspired room-field reconstruction. Original FL/FR remain intact;
  // adaptive early reflections and diffuse energy are added to the surround pair.
  DelayBuffer auroDelayL_{};
  DelayBuffer auroDelayR_{};
  std::array<AllPassDelay, 4> auroDiffusers_{};
  float auroEnergyMid_ = 0.0f;
  float auroEnergySide_ = 0.0f;
  float auroLfeState_ = 0.0f;

  // Pro Logic II-style directional steering with per-band dominance, a delayed
  // band-limited surround matrix, and independent stereo-surround decorrelators.
  std::array<float, 5> pl2LowL_{};
  std::array<float, 5> pl2LowR_{};
  std::array<float, 6> pl2EnergyL_{};
  std::array<float, 6> pl2EnergyR_{};
  std::array<float, 6> pl2Cross_{};
  std::array<float, 6> pl2MidEnergy_{};
  std::array<float, 6> pl2SideEnergy_{};
  std::array<float, 6> pl2Steer_{};
  DelayBuffer pl2DelayL_{};
  DelayBuffer pl2DelayR_{};
  float pl2LfeState_ = 0.0f;
  float pl2SurroundLowL_ = 0.0f;
  float pl2SurroundLowR_ = 0.0f;
  std::array<AllPassDelay, 4> pl2Diffusers_{};
  AVFilterGraph*   graph_     = nullptr;
  AVFilterContext* fsrc_      = nullptr; // abuffer
  AVFilterContext* fsink_     = nullptr; // abuffersink
  AVAudioFifo*     fifo_      = nullptr; // accumulates filtered 5.1 fltp samples
  AVFrame*         filtFrame_ = nullptr; // scratch for draining the sink
  AVFrame*         filterInputFrame_ = nullptr; // reusable, preallocated filter input frame
  int64_t          filterInputPts_ = 0;
  int              surroundWindowSize_ = 4096;
  int              surroundHopFrames_ = kSurroundFilterHopFrames;

  // Dynamic upmix: input is multichannel (e.g. 5.1 cable) but we detect at runtime
  // whether the content is actually stereo (non-FL/FR channels silent) and upmix it.
  // The FFT graph handles front-only content; it is bypassed while discrete 5.1
  // channels are active and pre-warmed during the existing native-layout hold.
  bool             dynamicUpmix_ = false;
  bool             alwaysUpmix_ = false;
  bool             dualStereo_ = false; // direct L/R copy to rear channels for stereo sources
  bool             dynamicFilterBypassed_ = false;
  bool             dynamicFilterNeedsWarmup_ = false;
  bool             dynamicFilterPrimed_ = false;
  bool             dynamicFilterActive_ = false;
  int              dynamicFilterWarmupFrames_ = 0;
  uint64_t         filterInputFramesProcessed_ = 0;
  Upmix            upmixMode_ = Upmix::Off;
  mutable bool     effectivelyStereo_ = true;
  mutable int      multichannelHoldFrames_ = 0; // hysteresis hold for native 5.1 streams
  AVChannelLayout  filterInLayout_{}; // layout fed to the filter graph (stereo in dynamic mode)
  std::vector<uint8_t> stereoExtract_; // buffer for extracted FL+FR frames

  AVChannelLayout  inLayout_{};
  AVSampleFormat   inSampleFmt_ = AV_SAMPLE_FMT_FLT;
  int              sampleRate_ = 48000;
  int              framesPerPacket_ = 0;
  std::array<std::atomic<float>, 6> channelGainLinear_;
  int64_t          nextPts_ = 0;

  // Scratch state used by OnWritePacket() during a single EncodePacket() call.
  uint8_t* writeDst_ = nullptr;
  int      writeCap_ = 0;
  int      writeLen_ = 0;
};
