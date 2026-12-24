#pragma once
#include "vecmath.h"

#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Audio (Sprint 3): deterministic simulation emits SoundEvent entries (stored in Game::soundEvents and in the
// headless report); the runtime / Studio plays them through XAudio2 (Windows SDK, no extra DLLs). When no audio
// device is available AudioEngine::init() returns false and the game simply stays silent.

struct SoundEvent {
  std::string name;  // "collect" | "jump" | "clear" | "trigger"
  Vec3 pos{0.0f, 0.0f, 0.0f};
  float volume = 1.0f;
};

// Horizontal right vector of the listener for stereo panning (forward = target - eye, projected to XZ).
inline Vec3 audioListenerRight(const Vec3& eye, const Vec3& target) {
  const float fx = target.x - eye.x;
  const float fz = target.z - eye.z;
  const float len = std::sqrt(fx * fx + fz * fz);
  if (len < 1e-5f) return Vec3{1.0f, 0.0f, 0.0f};
  return Vec3{-fz / len, 0.0f, fx / len};
}

struct AudioSfxDef {
  std::string name;  // event name
  std::string clip;  // WAV asset path (e.g. assets/sounds/collect.wav)
  float volume = 1.0f;
};

struct AudioBgmDef {
  std::string clip;
  float volume = 0.35f;
  float fade = 1.0f;  // crossfade / fade-in seconds
};

struct AudioCfg {
  float master = 0.8f;
  AudioBgmDef bgm;
  std::vector<AudioSfxDef> sfx;
};

class AudioEngine {
public:
  AudioEngine();
  ~AudioEngine();
  AudioEngine(const AudioEngine&) = delete;
  AudioEngine& operator=(const AudioEngine&) = delete;

  // Creates the XAudio2 device + mastering voice. Never throws: returns false when audio is unavailable.
  bool init();
  void shutdown();
  bool ready() const;

  // Scene audio definition (BGM clip + volume/fade, per-event SFX clips). Clips are loaded lazily.
  void setConfig(const AudioCfg& cfg);
  const AudioCfg& config() const;

  // User settings multipliers (0..1.5): master, bgm, sfx. Applied immediately to active voices.
  void setVolumes(float master, float bgm, float sfx);

  // Starts the configured BGM loop with fade-in (crossfades out any previous BGM voice).
  void startBgm();
  // Fades out all BGM voices (they are destroyed once silent).
  void stopBgm(float fadeSeconds = 0.4f);

  // Plays a sound event with 3D attenuation relative to listenerPos and stereo panning for mono clips
  // (listenerRight = horizontal right vector of the listener; see audioListenerRight()).
  void playEvent(const SoundEvent& ev, const Vec3& listenerPos, const Vec3& listenerRight = Vec3{1.0f, 0.0f, 0.0f});

  // Advances fade ramps and reaps finished voices. Call once per frame with the frame delta time.
  void update(float dt);

  int activeVoiceCount() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
