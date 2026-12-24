#include "audio.h"

#include <xaudio2.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <unordered_map>
#include <unordered_set>

#include "platform_win32.h"

namespace {

constexpr float kMaxAudibleDistance = 40.0f;
constexpr size_t kMaxSfxVoices = 48;

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

std::string resolveAudioFile(const std::string& rel) {
  namespace fs = std::filesystem;
  if (rel.empty()) return std::string();
  std::error_code ec;
  const fs::path asIs(rel);
  if (asIs.is_absolute()) return fs::exists(asIs, ec) ? asIs.string() : std::string();
  const fs::path cwdp = fs::current_path(ec) / asIs;
  if (fs::exists(cwdp, ec)) return cwdp.string();
  const fs::path exep = fs::path(exeDirWide()) / asIs;
  if (fs::exists(exep, ec)) return exep.string();
  return std::string();
}

}  // namespace

struct AudioEngine::Impl {
  struct Clip {
    std::vector<uint8_t> pcm;
    WAVEFORMATEX fmt{};
    float duration = 0.0f;
  };

  struct Voice {
    IXAudio2SourceVoice* source = nullptr;
    std::shared_ptr<Clip> clip;  // keeps the PCM buffer alive while queued
    float base = 1.0f;           // clip volume * event volume * attenuation (or bgm volume)
    float ramp = 1.0f;           // 0..1 fade envelope
    float targetRamp = 1.0f;
    float rampRate = 0.0f;       // ramp units per second
    int category = 0;            // 0 = sfx, 1 = bgm
    bool fadingOut = false;
    float appliedVolume = -1.0f;
    float pan = 0.0f;            // -1 (left) .. +1 (right), applied to mono clips only
    float appliedPan = 999.0f;
  };

  IXAudio2* xa = nullptr;
  IXAudio2MasteringVoice* master = nullptr;
  int masterChannels = 2;
  AudioCfg cfg;
  float masterVol = 1.0f;
  float bgmVol = 1.0f;
  float sfxVol = 1.0f;
  std::unordered_map<std::string, std::shared_ptr<Clip>> clips;
  std::unordered_set<std::string> failedClips;
  std::vector<Voice> voices;

  std::shared_ptr<Clip> loadClip(const std::string& rel) {
    if (rel.empty()) return nullptr;
    const auto found = clips.find(rel);
    if (found != clips.end()) return found->second;
    if (failedClips.count(rel)) return nullptr;
    const std::string path = resolveAudioFile(rel);
    std::shared_ptr<Clip> clip;
    if (!path.empty()) {
      std::ifstream f(std::filesystem::path(path), std::ios::binary);
      if (f) {
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (bytes.size() > 12 && std::memcmp(bytes.data(), "RIFF", 4) == 0 && std::memcmp(bytes.data() + 8, "WAVE", 4) == 0) {
          auto c = std::make_shared<Clip>();
          bool haveFmt = false;
          bool haveData = false;
          size_t pos = 12;
          uint16_t formatTag = 0;
          uint16_t channels = 0;
          uint32_t sampleRate = 0;
          uint16_t bits = 0;
          while (pos + 8 <= bytes.size()) {
            const uint8_t* id = bytes.data() + pos;
            const uint32_t sz = rd32(bytes.data() + pos + 4);
            const size_t body = pos + 8;
            if (body + sz > bytes.size()) break;
            if (std::memcmp(id, "fmt ", 4) == 0 && sz >= 16) {
              formatTag = rd16(bytes.data() + body);
              channels = rd16(bytes.data() + body + 2);
              sampleRate = rd32(bytes.data() + body + 4);
              bits = rd16(bytes.data() + body + 14);
              haveFmt = true;
            } else if (std::memcmp(id, "data", 4) == 0) {
              c->pcm.assign(bytes.begin() + static_cast<ptrdiff_t>(body),
                            bytes.begin() + static_cast<ptrdiff_t>(body + sz));
              haveData = true;
            }
            pos = body + sz + (sz & 1u);
          }
          if (haveFmt && haveData && formatTag == 1 && bits == 16 && (channels == 1 || channels == 2) && sampleRate > 0 &&
              !c->pcm.empty()) {
            c->fmt.wFormatTag = WAVE_FORMAT_PCM;
            c->fmt.nChannels = channels;
            c->fmt.nSamplesPerSec = sampleRate;
            c->fmt.wBitsPerSample = 16;
            c->fmt.nBlockAlign = static_cast<WORD>(channels * 2);
            c->fmt.nAvgBytesPerSec = sampleRate * c->fmt.nBlockAlign;
            c->fmt.cbSize = 0;
            c->pcm.resize(c->pcm.size() - (c->pcm.size() % c->fmt.nBlockAlign));
            c->duration = static_cast<float>(c->pcm.size() / c->fmt.nBlockAlign) / static_cast<float>(sampleRate);
            clip = c;
          }
        }
      }
    }
    if (!clip) {
      failedClips.insert(rel);
      return nullptr;
    }
    clips[rel] = clip;
    return clip;
  }

  Voice* startVoice(const std::shared_ptr<Clip>& clip, float base, bool loop, int category, float fadeInSeconds,
                    float pan = 0.0f) {
    if (!xa || !clip) return nullptr;
    IXAudio2SourceVoice* sv = nullptr;
    if (FAILED(xa->CreateSourceVoice(&sv, &clip->fmt))) return nullptr;
    XAUDIO2_BUFFER buf{};
    buf.Flags = XAUDIO2_END_OF_STREAM;
    buf.AudioBytes = static_cast<UINT32>(clip->pcm.size());
    buf.pAudioData = clip->pcm.data();
    buf.LoopCount = loop ? XAUDIO2_LOOP_INFINITE : 0;
    if (FAILED(sv->SubmitSourceBuffer(&buf))) {
      sv->DestroyVoice();
      return nullptr;
    }
    Voice v;
    v.source = sv;
    v.clip = clip;
    v.base = base;
    v.category = category;
    v.pan = std::clamp(pan, -1.0f, 1.0f);
    if (fadeInSeconds > 0.0f) {
      v.ramp = 0.0f;
      v.targetRamp = 1.0f;
      v.rampRate = 1.0f / fadeInSeconds;
    } else {
      v.ramp = 1.0f;
      v.targetRamp = 1.0f;
      v.rampRate = 0.0f;
    }
    voices.push_back(std::move(v));
    applyVolume(voices.back(), true);
    applyPan(voices.back(), true);
    sv->Start(0);
    return &voices.back();
  }

  // Stereo pan for mono voices: linear balance (center = 1/1, hard left = 1/0, hard right = 0/1).
  void applyPan(Voice& v, bool force) {
    if (!v.source || !v.clip || masterChannels != 2) return;
    if (v.clip->fmt.nChannels != 1) return;  // XAudio2 output matrices are identity-only for stereo sources on the master path
    const float pan = std::clamp(v.pan, -1.0f, 1.0f);
    if (!force && std::fabs(pan - v.appliedPan) < 0.002f) return;
    const float matrix[2] = {pan > 0.0f ? 1.0f - pan : 1.0f, pan < 0.0f ? 1.0f + pan : 1.0f};
    v.source->SetOutputMatrix(master, 1, 2, matrix);
    v.appliedPan = pan;
  }

  void applyVolume(Voice& v, bool force) {
    if (!v.source) return;
    const float catVol = v.category == 1 ? bgmVol : sfxVol;
    const float eff = std::clamp(v.base * v.ramp * masterVol * catVol, 0.0f, 8.0f);
    if (force || std::fabs(eff - v.appliedVolume) > 0.0005f) {
      v.source->SetVolume(eff);
      v.appliedVolume = eff;
    }
  }

  void destroyVoice(Voice& v) {
    if (v.source) {
      v.source->Stop(0);
      v.source->FlushSourceBuffers();
      v.source->DestroyVoice();
      v.source = nullptr;
    }
  }

  const AudioSfxDef* findSfx(const std::string& name) const {
    for (const AudioSfxDef& d : cfg.sfx) {
      if (d.name == name) return &d;
    }
    return nullptr;
  }
};

AudioEngine::AudioEngine() : impl_(std::make_unique<Impl>()) {}
AudioEngine::~AudioEngine() { shutdown(); }

bool AudioEngine::init() {
  if (impl_->xa) return true;
  IXAudio2* xa = nullptr;
  if (FAILED(XAudio2Create(&xa, 0, XAUDIO2_DEFAULT_PROCESSOR)) || !xa) return false;
  IXAudio2MasteringVoice* master = nullptr;
  if (FAILED(xa->CreateMasteringVoice(&master))) {
    xa->Release();
    return false;
  }
  impl_->masterChannels = 2;
  DWORD mask = 0;
  if (SUCCEEDED(master->GetChannelMask(&mask))) {
    int ch = 0;
    while (mask) {
      ch += static_cast<int>(mask & 1u);
      mask >>= 1;
    }
    if (ch > 0) impl_->masterChannels = ch;
  }
  impl_->xa = xa;
  impl_->master = master;
  return true;
}

bool AudioEngine::ready() const { return impl_->xa != nullptr; }

void AudioEngine::shutdown() {
  for (Impl::Voice& v : impl_->voices) impl_->destroyVoice(v);
  impl_->voices.clear();
  if (impl_->master) {
    impl_->master->DestroyVoice();
    impl_->master = nullptr;
  }
  if (impl_->xa) {
    impl_->xa->Release();
    impl_->xa = nullptr;
  }
}

void AudioEngine::setConfig(const AudioCfg& cfg) { impl_->cfg = cfg; }
const AudioCfg& AudioEngine::config() const { return impl_->cfg; }

void AudioEngine::setVolumes(float master, float bgm, float sfx) {
  impl_->masterVol = std::clamp(master, 0.0f, 1.5f);
  impl_->bgmVol = std::clamp(bgm, 0.0f, 1.5f);
  impl_->sfxVol = std::clamp(sfx, 0.0f, 1.5f);
  for (Impl::Voice& v : impl_->voices) impl_->applyVolume(v, true);
}

void AudioEngine::startBgm() {
  if (!impl_->xa || impl_->cfg.bgm.clip.empty()) return;
  for (const Impl::Voice& v : impl_->voices) {
    if (v.category == 1 && !v.fadingOut && v.ramp > 0.01f) return;  // BGM already playing
  }
  const std::shared_ptr<Impl::Clip> clip = impl_->loadClip(impl_->cfg.bgm.clip);
  if (!clip) return;
  const float fade = std::max(0.05f, impl_->cfg.bgm.fade);
  impl_->startVoice(clip, impl_->cfg.bgm.volume, true, 1, fade);
}

void AudioEngine::stopBgm(float fadeSeconds) {
  const float fade = std::max(0.05f, fadeSeconds);
  for (Impl::Voice& v : impl_->voices) {
    if (v.category != 1) continue;
    v.fadingOut = true;
    v.targetRamp = 0.0f;
    v.rampRate = 1.0f / fade;
  }
}

void AudioEngine::playEvent(const SoundEvent& ev, const Vec3& listenerPos, const Vec3& listenerRight) {
  if (!impl_->xa) return;
  const AudioSfxDef* def = impl_->findSfx(ev.name);
  if (!def) return;
  const std::shared_ptr<Impl::Clip> clip = impl_->loadClip(def->clip);
  if (!clip) return;
  // Count active SFX voices; drop the request when the pool is saturated instead of allocating unboundedly.
  size_t sfxCount = 0;
  for (const Impl::Voice& v : impl_->voices) {
    if (v.category == 0) sfxCount++;
  }
  if (sfxCount >= kMaxSfxVoices) return;
  const float dist = vlen(ev.pos - listenerPos);
  const float att = std::clamp(1.0f - dist / kMaxAudibleDistance, 0.0f, 1.0f);
  if (att <= 0.001f) return;
  const float base = def->volume * ev.volume * att;
  // Stereo pan: project the horizontal direction to the sound onto the listener's right vector.
  float pan = 0.0f;
  const float relX = ev.pos.x - listenerPos.x;
  const float relZ = ev.pos.z - listenerPos.z;
  const float rl = std::sqrt(relX * relX + relZ * relZ);
  const float ll = std::sqrt(listenerRight.x * listenerRight.x + listenerRight.z * listenerRight.z);
  if (rl > 1e-4f && ll > 1e-4f) {
    pan = std::clamp((relX * listenerRight.x + relZ * listenerRight.z) / (rl * ll), -1.0f, 1.0f) * 0.85f;
  }
  impl_->startVoice(clip, base, false, 0, 0.0f, pan);
}

void AudioEngine::update(float dt) {
  if (!impl_->xa) return;
  for (Impl::Voice& v : impl_->voices) {
    if (v.ramp != v.targetRamp && v.rampRate > 0.0f) {
      const float step = v.rampRate * std::max(0.0f, dt);
      if (v.ramp < v.targetRamp) v.ramp = std::min(v.targetRamp, v.ramp + step);
      else v.ramp = std::max(v.targetRamp, v.ramp - step);
    }
    impl_->applyVolume(v, false);
  }
  // Reap finished SFX and silent faded-out BGM voices.
  size_t write = 0;
  for (size_t i = 0; i < impl_->voices.size(); ++i) {
    Impl::Voice& v = impl_->voices[i];
    bool finished = false;
    XAUDIO2_VOICE_STATE state{};
    if (v.source) v.source->GetState(&state, 0);
    if (state.BuffersQueued == 0 && v.ramp >= 1.0f) finished = true;
    if ((v.fadingOut || v.targetRamp <= 0.0f) && v.ramp <= 0.0001f) finished = true;
    if (finished) {
      impl_->destroyVoice(v);
      continue;
    }
    if (write != i) impl_->voices[write] = std::move(v);
    write++;
  }
  impl_->voices.resize(write);
}

int AudioEngine::activeVoiceCount() const { return static_cast<int>(impl_->voices.size()); }
