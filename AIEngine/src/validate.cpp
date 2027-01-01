#include "validate.h"

#include "gltf_loader.h"
#include "platform_win32.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <unordered_map>

namespace {

namespace fs = std::filesystem;

fs::path pathFromUtf8(const std::string& s) {
  if (s.empty()) return fs::path();
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return fs::path(w);
}

std::string resolveFile(const std::string& rootDir, const std::string& rel) {
  if (rel.empty()) return std::string();
  std::error_code ec;
  const fs::path rp = pathFromUtf8(rel);
  if (rp.is_absolute()) return fs::exists(rp, ec) ? rp.string() : std::string();
  if (!rootDir.empty()) {
    const fs::path p = pathFromUtf8(rootDir) / rp;
    if (fs::exists(p, ec)) return p.string();
  }
  const fs::path cwdp = fs::current_path(ec) / rp;
  if (fs::exists(cwdp, ec)) return cwdp.string();
  const fs::path exep = fs::path(exeDirWide()) / rp;
  if (fs::exists(exep, ec)) return exep.string();
  return std::string();
}

// Resolves flow.nextScene: absolute paths as-is; relative paths try the current scene's directory first,
// then rootDir (project root). Returns an existing file path or an empty string.
std::string resolveNextSceneFile(const std::string& rootDir, const std::string& scenePath, const std::string& rel) {
  std::error_code ec;
  const fs::path rp = pathFromUtf8(rel);
  auto isFile = [&ec](const fs::path& p) { return fs::is_regular_file(p, ec); };
  if (rp.is_absolute()) return isFile(rp) ? rp.string() : std::string();
  if (!scenePath.empty()) {
    const fs::path sp = pathFromUtf8(scenePath);
    if (sp.has_parent_path()) {
      const fs::path p = sp.parent_path() / rp;
      if (isFile(p)) return p.string();
    }
  }
  if (!rootDir.empty()) {
    const fs::path p = pathFromUtf8(rootDir) / rp;
    if (isFile(p)) return p.string();
  }
  return std::string();
}

bool fileStartsWith(const std::string& path, const char* magic, size_t n) {
  std::ifstream f(pathFromUtf8(path), std::ios::binary);
  if (!f) return false;
  char buf[16]{};
  f.read(buf, static_cast<std::streamsize>(n));
  return f.gcount() == static_cast<std::streamsize>(n) && std::memcmp(buf, magic, n) == 0;
}

bool inspectWav(const std::string& path, int& channels, int& sampleRate, int& bits, float& duration) {
  std::ifstream f(pathFromUtf8(path), std::ios::binary);
  if (!f) return false;
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0)
    return false;
  auto rd16 = [](const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); };
  auto rd32 = [](const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
  };
  size_t pos = 12;
  bool gotFmt = false;
  bool gotData = false;
  size_t dataBytes = 0;
  channels = 0;
  sampleRate = 0;
  bits = 0;
  while (pos + 8 <= bytes.size()) {
    const uint8_t* id = bytes.data() + pos;
    const uint32_t sz = rd32(bytes.data() + pos + 4);
    const size_t body = pos + 8;
    if (body + sz > bytes.size()) break;
    if (std::memcmp(id, "fmt ", 4) == 0 && sz >= 16) {
      const uint16_t tag = rd16(bytes.data() + body);
      channels = rd16(bytes.data() + body + 2);
      sampleRate = static_cast<int>(rd32(bytes.data() + body + 4));
      bits = rd16(bytes.data() + body + 14);
      gotFmt = (tag == 1);
    } else if (std::memcmp(id, "data", 4) == 0) {
      gotData = true;
      dataBytes = sz;
    }
    pos = body + sz + (sz & 1u);
  }
  if (!gotFmt || !gotData || sampleRate <= 0 || channels <= 0 || bits != 16) return false;
  const int blockAlign = channels * 2;
  duration = static_cast<float>(dataBytes / static_cast<size_t>(blockAlign)) / static_cast<float>(sampleRate);
  return true;
}

bool isKnownToken(const std::string& name) {
  return name == "collected" || name == "remaining" || name == "total" || name == "time" || name == "frame";
}

void checkTokens(const std::string& text, const std::string& where, const char* severity, ValidationResult& out) {
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] != '{') continue;
    const size_t close = text.find('}', i + 1);
    if (close == std::string::npos) break;
    const std::string name = text.substr(i + 1, close - i - 1);
    const bool ok = std::all_of(name.begin(), name.end(), [](unsigned char c) {
      return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
    if (ok && !name.empty() && !isKnownToken(name)) {
      out.issues.push_back(ValidationIssue{severity, where + ": unknown placeholder '{" + name +
                                                        "}' (known: {collected} {remaining} {total} {time} {frame})"});
      if (std::string(severity) == "error") out.errorCount++;
      else out.warningCount++;
    }
    i = close;
  }
}

void addError(ValidationResult& out, const std::string& msg) {
  out.issues.push_back(ValidationIssue{"error", msg});
  out.errorCount++;
}

void addWarning(ValidationResult& out, const std::string& msg) {
  out.issues.push_back(ValidationIssue{"warning", msg});
  out.warningCount++;
}

}  // namespace

ValidationResult validateScene(const SceneDef& scene, const std::string& rootDir, const std::string& scenePath) {
  ValidationResult out;
  out.entityCount = static_cast<int>(scene.entities.size());
  out.hudWidgetCount = static_cast<int>(scene.hud.widgets.size());
  out.sfxCount = static_cast<int>(scene.audio.sfx.size());
  out.lightCount = static_cast<int>(scene.render.lights.size());
  for (const EntityDef& e : scene.entities) {
    if (e.collectible) out.collectibleCount++;
    if (e.trigger) out.triggerCount++;
    if (e.solid) out.solidCount++;
    if (e.dynamic) out.dynamicCount++;
  }

  // ------------------------------------------------------------ Entities
  std::set<std::string> ids;
  int playerCount = 0;
  int orbCount = 0;
  for (size_t i = 0; i < scene.entities.size(); ++i) {
    const EntityDef& e = scene.entities[i];
    const std::string where = "entity '" + e.id + "'";
    if (e.id.empty()) addError(out, "entity #" + std::to_string(i + 1) + " has an empty id");
    if (!ids.insert(e.id).second) addError(out, "duplicate entity id '" + e.id + "'");
    if (e.id.find_first_of(" \t") != std::string::npos) addWarning(out, where + ": id contains whitespace");
    if (e.id == "player") playerCount++;
    if (e.scale.x <= 0.0f || e.scale.y <= 0.0f || e.scale.z <= 0.0f)
      addError(out, where + ": scale must be positive (got " + std::to_string(e.scale.x) + ", " +
                        std::to_string(e.scale.y) + ", " + std::to_string(e.scale.z) + ")");
    if (e.pos.x < -scene.arenaHalf - 2.0f || e.pos.x > scene.arenaHalf + 2.0f || e.pos.z < -scene.arenaHalf - 2.0f ||
        e.pos.z > scene.arenaHalf + 2.0f)
      addWarning(out, where + ": position is outside the arena (arenaHalf=" + std::to_string(scene.arenaHalf) + ")");
    if (e.pos.y < -0.5f) addWarning(out, where + ": position is below the floor (y=" + std::to_string(e.pos.y) + ")");
    if (e.dynamic && e.radius <= 0.0f) addError(out, where + ": dynamic body radius must be > 0");
    if (e.metallic < 0.0f || e.metallic > 1.0f)
      addError(out, where + ": metallic must be in 0..1 (got " + std::to_string(e.metallic) + ")");
    if (e.roughness < 0.0f || e.roughness > 1.0f)
      addError(out, where + ": roughness must be in 0..1 (got " + std::to_string(e.roughness) + ")");
    if (e.emissiveIntensity < 0.0f || e.emissiveIntensity > 20.0f)
      addError(out, where + ": emissiveIntensity must be in 0..20 (got " + std::to_string(e.emissiveIntensity) + ")");
    if (e.solid && std::fmod(std::fabs(e.yawDeg), 360.0f) > 0.01f)
      addWarning(out, where + ": solid box collider is axis-aligned; yawDeg only rotates rendering (collision will not match arbitrarily rotated cubes)");
    if (e.id == "player" && e.yawDeg != 0.0f)
      addWarning(out, where + ": player yawDeg is ignored (player yaw is driven by movement input)");
    if (e.opacity < 0.0f || e.opacity > 1.0f)
      addError(out, where + ": opacity must be in 0..1 (got " + std::to_string(e.opacity) + ")");
    if (!e.model.empty() && e.opacity < 0.999f)
      addWarning(out, where + ": opacity is ignored for glTF/GLB models (transparent models are not supported yet)");
    if (e.solid && e.mesh != MeshKind::Cube)
      addWarning(out, where + ": 'solid' uses a box collider sized by 'scale'; this mesh is not a cube");
    if (e.collectible) {
      orbCount++;
      if (e.collectRadius <= 0.0f) addError(out, where + ": collectible radius must be > 0");
      if (e.mesh != MeshKind::Diamond) addWarning(out, where + ": collectible is usually a 'diamond' mesh");
      if (std::fabs(e.pos.x) > scene.arenaHalf || std::fabs(e.pos.z) > scene.arenaHalf)
        addWarning(out, where + ": collectible center is outside the arena walls and may be unreachable");
    }
    if (e.emitter) {
      if (!(e.emitRate > 0.0f)) addError(out, where + ": emitter.rate must be > 0");
      if (!(e.emitLife > 0.0f)) addError(out, where + ": emitter.life must be > 0");
      if (e.emitSpeed < 0.0f) addError(out, where + ": emitter.speed must be >= 0");
      if (!(e.emitSize > 0.0f)) addError(out, where + ": emitter.size must be > 0");
      if (e.emitRadius < 0.0f) addError(out, where + ": emitter.radius must be >= 0");
      if (e.emitGravity < -30.0f || e.emitGravity > 30.0f) addError(out, where + ": emitter.gravity must be in -30..30");
      if (e.emitDrag < 0.0f || e.emitDrag > 10.0f) addError(out, where + ": emitter.drag must be in 0..10");
      if (!(e.emitFadeIn >= 0.0f) || e.emitFadeIn > kEmitFadeInMax)
        addError(out, where + ": emitter.fadeIn must be in 0..2");
      if (!(e.emitSoftDistance >= 0.0f) || e.emitSoftDistance > kEmitSoftDistanceMax)
        addError(out, where + ": emitter.softDistance must be in 0..5");
      if (e.emitRate * e.emitLife > 512.0f)
        addWarning(out, where + ": emitter rate*life is very high (" + std::to_string(e.emitRate * e.emitLife) +
                            "); particles are capped at 512");
    }
    if (e.trigger && e.triggerRadius <= 0.0f) addError(out, where + ": trigger radius must be > 0");
    if (e.dynamic && e.trigger) addWarning(out, where + ": moving entity with a trigger emits enter/exit as it moves");
    if (e.id == "player") {
      if (e.collectible) addError(out, where + ": the player cannot be a collectible");
      if (std::fabs(e.pos.x) > scene.arenaHalf || std::fabs(e.pos.z) > scene.arenaHalf)
        addError(out, where + ": player start position is outside the arena");
      if (e.pos.y < scene.player.radius - 0.05f)
        addWarning(out, where + ": player start is below ground and will be lifted to y=radius");
    }
    // Asset references
    auto checkPngRef = [&](const char* field, const std::string& rel) {
      if (rel.empty()) return;
      const std::string tp = resolveFile(rootDir, rel);
      if (tp.empty()) {
        addError(out, where + ": " + field + " file not found: " + rel);
      } else if (!fileStartsWith(tp, "\x89PNG\r\n\x1a\n", 8)) {
        addError(out, where + ": " + field + " is not a PNG file (expected PNG signature): " + rel);
      }
    };
    checkPngRef("texture", e.texture);
    checkPngRef("normalTexture", e.normalTexture);
    checkPngRef("ormTexture", e.ormTexture);
    checkPngRef("emitter.texture", e.emitTexture);
    if (!e.model.empty() && (!e.normalTexture.empty() || !e.ormTexture.empty()))
      addWarning(out, where + ": normalTexture/ormTexture apply to procedural meshes only; model materials are used for glTF/GLB");
    if (!e.model.empty()) {
      const std::string mp = resolveFile(rootDir, e.model);
      if (mp.empty()) {
        addError(out, where + ": model file not found: " + e.model);
      } else {
        const bool glb = fileStartsWith(mp, "glTF", 4);
        bool gltfJson = false;
        {
          std::ifstream mf(pathFromUtf8(mp), std::ios::binary);
          std::string head(256, '\0');
          mf.read(head.data(), 256);
          head.resize(static_cast<size_t>(mf.gcount()));
          const size_t first = head.find_first_not_of(" \t\r\n");
          gltfJson = first != std::string::npos && head[first] == '{';
        }
        if (!glb && !gltfJson) addError(out, where + ": model is not a glTF/GLB file: " + e.model);
      }
    }
    if (e.anim) {
      if (e.animClip.empty()) addError(out, where + ": anim.clip must not be empty");
      if (!std::isfinite(e.animSpeed) || e.animSpeed < -10.0f || e.animSpeed > 10.0f)
        addError(out, where + ": anim.speed must be in -10..10 (got " + std::to_string(e.animSpeed) + ")");
      if (!std::isfinite(e.animStart))
        addError(out, where + ": anim.start must be a finite number");
      if (!std::isfinite(e.animFade) || e.animFade < 0.0f || e.animFade > kAnimFadeMax)
        addError(out, where + ": anim.fade must be in 0.." + std::to_string(static_cast<int>(kAnimFadeMax)) +
                             " seconds (got " + std::to_string(e.animFade) + ")");
      if (!std::isfinite(e.animMoveThreshold) || e.animMoveThreshold < kAnimMoveThresholdMin ||
          e.animMoveThreshold > kAnimMoveThresholdMax)
        addError(out, where + ": anim.moveThreshold must be in 0.." +
                            std::to_string(static_cast<int>(kAnimMoveThresholdMax)) + " units/s (got " +
                            std::to_string(e.animMoveThreshold) + ")");
      if (e.model.empty()) {
        addWarning(out, where + ": anim applies to skinned glTF/GLB models only (set 'model')");
      } else {
        const std::string mp = resolveFile(rootDir, e.model);
        if (!mp.empty()) {
          try {
            const GltfModel gm = loadGltfModel(mp);
            bool hasSkin = false;
            for (const GltfInstance& gi : gm.instances) {
              if (gi.skin >= 0) hasSkin = true;
            }
            if (!hasSkin) addWarning(out, where + ": model has no skin; anim is ignored: " + e.model);
            std::string names;
            for (const GltfAnimation& a : gm.animations) {
              if (!names.empty()) names += ", ";
              names += "'" + a.name + "'";
            }
            const std::string clipList = names.empty() ? std::string("none") : names;
            auto checkClip = [&](const char* key, const std::string& clipName) {
              if (clipName.empty()) return;
              for (const GltfAnimation& a : gm.animations) {
                if (a.name == clipName) return;
              }
              addError(out, where + ": anim." + key + " '" + clipName + "' not found in model (clips: " + clipList + ")");
            };
            // Sprint 40: anim.moveClip (when set) must name a clip of the same model, listed like anim.clip.
            checkClip("clip", e.animClip);
            checkClip("moveClip", e.animMoveClip);
          } catch (const std::exception& ex) {
            addError(out, where + ": model failed to load: " + std::string(ex.what()));
          }
        }
      }
    }
  }
  if (playerCount != 1) addError(out, "scene must contain exactly one entity with id 'player' (found " +
                                         std::to_string(playerCount) + ")");
  if (orbCount == 0) addWarning(out, "scene has no collectibles (clear condition can never be reached)");

  // Flow events: target / trigger references and spawn sanity.
  auto findDef = [&scene](const std::string& id) -> const EntityDef* {
    for (const EntityDef& e : scene.entities) {
      if (e.id == id) return &e;
    }
    return nullptr;
  };
  for (size_t fi = 0; fi < scene.flowEvents.size(); ++fi) {
    const FlowEventDef& fe = scene.flowEvents[fi];
    const std::string where = "flow.events #" + std::to_string(fi + 1);
    const EntityDef* target = findDef(fe.target);
    if (!target) addError(out, where + ": target entity not found: '" + fe.target + "'");
    if (fe.action == "deactivate" && fe.target == "player")
      addError(out, where + ": the player cannot be deactivated");
    if (fe.action == "spawn" && target && target->active)
      addWarning(out, where + ": spawn target '" + fe.target + "' is initially active (spawn only activates inactive entities)");
    if (fe.action == "sound") {
      if (fe.sound.empty()) {
        addError(out, where + ": action 'sound' requires a non-empty 'sound' SFX name");
      } else {
        bool knownSfx = false;
        for (const AudioSfxDef& sf : scene.audio.sfx) {
          if (sf.name == fe.sound) {
            knownSfx = true;
            break;
          }
        }
        if (!knownSfx) addWarning(out, where + ": sound '" + fe.sound + "' is not defined in audio.sfx");
      }
    }
    if (fe.action == "anim") {
      // Sprint 33: action "anim" needs a clip name and an animated target whose model actually contains that clip.
      if (fe.clip.empty()) addError(out, where + ": action 'anim' requires 'clip'");
      if (target) {
        if (!target->anim)
          addError(out, where + ": anim target '" + fe.target + "' has no 'anim' block");
        if (target->model.empty()) {
          addError(out, where + ": anim target '" + fe.target + "' has no model (anim requires a skinned glTF/GLB model)");
        } else {
          const std::string mp = resolveFile(rootDir, target->model);
          if (!mp.empty()) {
            try {
              const GltfModel gm = loadGltfModel(mp);
              bool hasSkin = false;
              for (const GltfInstance& gi : gm.instances) {
                if (gi.skin >= 0) hasSkin = true;
              }
              if (!hasSkin)
                addWarning(out, where + ": anim target '" + fe.target + "' model has no skin; anim is ignored: " +
                                    target->model);
              if (!fe.clip.empty()) {
                bool found = false;
                std::string names;
                for (const GltfAnimation& a : gm.animations) {
                  if (a.name == fe.clip) found = true;
                  if (!names.empty()) names += ", ";
                  names += "'" + a.name + "'";
                }
                if (!found)
                  addError(out, where + ": anim target '" + fe.target + "' clip '" + fe.clip +
                                      "' not found in model (clips: " +
                                      (names.empty() ? std::string("none") : names) + ")");
              }
            } catch (const std::exception& ex) {
              addError(out, where + ": anim target '" + fe.target + "' model failed to load: " + std::string(ex.what()));
            }
          }
        }
      }
    } else if (!fe.clip.empty()) {
      addError(out, where + ": 'clip' is only valid with action 'anim'");
    }
    if (fe.when.rfind("trigger:", 0) == 0) {
      const size_t colon = fe.when.rfind(':');
      if (colon != std::string::npos && colon > 8) {
        const std::string tid = fe.when.substr(8, colon - 8);
        const EntityDef* trg = findDef(tid);
        if (!trg) addError(out, where + ": trigger entity not found: '" + tid + "'");
        else if (!trg->trigger) addError(out, where + ": trigger entity '" + tid + "' has no 'trigger' block");
      }
    }
  }
  // Post-clear scene transition (flow.nextScene / flow.nextDelay).
  if (!std::isfinite(scene.nextDelay) || scene.nextDelay < kNextSceneDelayMin || scene.nextDelay > kNextSceneDelayMax)
    addError(out, "flow.nextDelay must be in 0..60 seconds (got " + std::to_string(scene.nextDelay) + ")");
  if (!scene.nextScene.empty()) {
    const std::string resolved = resolveNextSceneFile(rootDir, scenePath, scene.nextScene);
    if (resolved.empty()) {
      std::string where;
      if (!scenePath.empty()) where += "the scene directory of '" + scenePath + "'";
      if (!rootDir.empty()) {
        if (!where.empty()) where += " and ";
        where += "project root '" + rootDir + "'";
      }
      addError(out, "flow.nextScene file not found: " + scene.nextScene +
                        (where.empty() ? std::string() : " (searched " + where + ")"));
    }
  } else if (scene.nextDelay != kNextSceneDelayDefault) {
    addWarning(out, "flow.nextDelay has no effect without flow.nextScene");
  }
  for (const EntityDef& e : scene.entities) {
    if (e.id == "player" && !e.active) addError(out, "entity 'player': the player must start active");
  }
  if (scene.player.moveSpeed <= 0.0f) addError(out, "player.moveSpeed must be > 0");
  if (scene.camera.fovDeg < 10.0f || scene.camera.fovDeg > 150.0f)
    addWarning(out, "camera.fovDeg is unusual (" + std::to_string(scene.camera.fovDeg) + ")");
  if (scene.camera.mode == "thirdPerson" && scene.camera.distance <= 0.5f)
    addError(out, "camera.distance must be > 0.5 in thirdPerson mode");

  // ------------------------------------------------------------ Lighting (Sprint 7 PBR) + post-processing (Sprint 9/13/18)
  if (scene.render.sunColor.x < 0.0f || scene.render.sunColor.y < 0.0f || scene.render.sunColor.z < 0.0f ||
      scene.render.sunColor.x > 4.0f || scene.render.sunColor.y > 4.0f || scene.render.sunColor.z > 4.0f)
    addError(out, "render.sunColor components must be in 0..4");
  if (scene.render.sunIntensity < 0.0f || scene.render.sunIntensity > 20.0f)
    addError(out, "render.sunIntensity must be in 0..20 (got " + std::to_string(scene.render.sunIntensity) + ")");
  if (scene.render.exposure < 0.1f || scene.render.exposure > 4.0f)
    addError(out, "render.exposure must be in 0.1..4 (got " + std::to_string(scene.render.exposure) + ")");
  if (scene.render.saturation < 0.0f || scene.render.saturation > 2.0f)
    addError(out, "render.saturation must be in 0..2 (got " + std::to_string(scene.render.saturation) + ")");
  if (scene.render.contrast < 0.5f || scene.render.contrast > 2.0f)
    addError(out, "render.contrast must be in 0.5..2 (got " + std::to_string(scene.render.contrast) + ")");
  if (scene.render.bloom < 0.0f || scene.render.bloom > 3.0f)
    addError(out, "render.bloom must be in 0..3 (got " + std::to_string(scene.render.bloom) + ")");
  if (scene.render.bloomThreshold < 0.0f || scene.render.bloomThreshold > 1.5f)
    addError(out, "render.bloomThreshold must be in 0..1.5 (got " + std::to_string(scene.render.bloomThreshold) + ")");
  if (scene.render.anisotropy < 1 || scene.render.anisotropy > 16)
    addError(out, "render.anisotropy must be an integer in 1..16 (got " + std::to_string(scene.render.anisotropy) + ")");
  if (scene.render.ao < 0.0f || scene.render.ao > 1.0f)
    addError(out, "render.ao must be in 0..1 (got " + std::to_string(scene.render.ao) + ")");
  if (scene.render.aoRadius < 0.05f || scene.render.aoRadius > 4.0f)
    addError(out, "render.aoRadius must be in 0.05..4 (got " + std::to_string(scene.render.aoRadius) + ")");
  if (scene.render.environmentIntensity < 0.0f || scene.render.environmentIntensity > 4.0f)
    addError(out, "render.environmentIntensity must be in 0..4 (got " +
                      std::to_string(scene.render.environmentIntensity) + ")");
  // Sprint 41: automatic eye adaptation.
  if (!std::isfinite(scene.render.autoExposureSpeed) || scene.render.autoExposureSpeed < 0.0f ||
      scene.render.autoExposureSpeed > kAutoExposureSpeedMax)
    addError(out, "render.autoExposureSpeed must be in 0..10 (got " + std::to_string(scene.render.autoExposureSpeed) + ")");
  if (!std::isfinite(scene.render.autoExposureMin) || scene.render.autoExposureMin < kAutoExposureMinLo ||
      scene.render.autoExposureMin > kAutoExposureMinHi)
    addError(out, "render.autoExposureMin must be in 0.05..4 (got " + std::to_string(scene.render.autoExposureMin) + ")");
  if (!std::isfinite(scene.render.autoExposureMax) || scene.render.autoExposureMax < kAutoExposureMaxLo ||
      scene.render.autoExposureMax > kAutoExposureMaxHi)
    addError(out, "render.autoExposureMax must be in 0.1..8 (got " + std::to_string(scene.render.autoExposureMax) + ")");
  if (scene.render.autoExposureMin > scene.render.autoExposureMax)
    addError(out, "render.autoExposureMin must be <= render.autoExposureMax (got " +
                      std::to_string(scene.render.autoExposureMin) + " > " + std::to_string(scene.render.autoExposureMax) + ")");
  if (!std::isfinite(scene.render.autoExposureKey) || scene.render.autoExposureKey < kAutoExposureKeyLo ||
      scene.render.autoExposureKey > kAutoExposureKeyHi)
    addError(out, "render.autoExposureKey must be in 0.01..2 (got " + std::to_string(scene.render.autoExposureKey) + ")");
  if (static_cast<int>(scene.render.lights.size()) > kMaxSceneLights)
    addError(out, "render.lights has " + std::to_string(scene.render.lights.size()) + " entries (max " +
                      std::to_string(kMaxSceneLights) + "; extra lights are ignored by the renderer)");
  for (size_t i = 0; i < scene.render.lights.size(); ++i) {
    const LightDef& l = scene.render.lights[i];
    const std::string where = "render.lights #" + std::to_string(i + 1) + " (" + l.type + ")";
    if (l.type != "point" && l.type != "spot") addError(out, where + ": unknown type (expected point or spot)");
    if (!(l.range > 0.0f)) addError(out, where + ": range must be > 0");
    if (l.intensity < 0.0f) addError(out, where + ": intensity must be >= 0");
    if (l.color.x < 0.0f || l.color.y < 0.0f || l.color.z < 0.0f || l.color.x > 1.0f || l.color.y > 1.0f ||
        l.color.z > 1.0f)
      addError(out, where + ": color components must be in 0..1");
    if (l.type == "spot") {
      if (l.innerConeDeg < 0.0f || l.outerConeDeg <= l.innerConeDeg || l.outerConeDeg > 89.0f)
        addError(out, where + ": cones must satisfy 0 <= innerConeDeg < outerConeDeg <= 89");
      const float dl = std::sqrt(l.dir.x * l.dir.x + l.dir.y * l.dir.y + l.dir.z * l.dir.z);
      if (dl < 1e-4f) addError(out, where + ": direction vector must be non-zero");
    }
    if (std::fabs(l.pos.x) > scene.arenaHalf + l.range || std::fabs(l.pos.z) > scene.arenaHalf + l.range)
      addWarning(out, where + ": position is far outside the arena");
    if (l.intensity > 40.0f)
      addWarning(out, where + ": intensity is very high (" + std::to_string(l.intensity) + ")");
  }

  // ------------------------------------------------------------ HUD + localization
  std::vector<std::unordered_map<std::string, std::string>> locales;
  std::vector<std::string> localeNames;
  {
    std::error_code ec;
    const fs::path locDir = (rootDir.empty() ? fs::current_path(ec) : pathFromUtf8(rootDir)) / "locales";
    if (fs::exists(locDir, ec) && fs::is_directory(locDir, ec)) {
      for (const fs::directory_entry& de : fs::directory_iterator(locDir, ec)) {
        if (!de.is_regular_file(ec) || de.path().extension() != ".json") continue;
        const std::string name = de.path().filename().string();
        try {
          const Json j = Json::parseFile(de.path().string());
          if (!j.isObject()) continue;
          std::unordered_map<std::string, std::string> table;
          for (const auto& kv : j.objectValue) {
            if (kv.second.isString()) table[kv.first] = kv.second.stringValue;
          }
          locales.push_back(std::move(table));
          localeNames.push_back(name);
        } catch (const std::exception& ex) {
          addError(out, "locale file locales/" + name + " failed to parse: " + ex.what());
        }
      }
    }
  }
  std::set<std::string> usedTextKeys;
  bool hasTitleWidget = false;
  bool hasClearedWidget = false;
  for (size_t i = 0; i < scene.hud.widgets.size(); ++i) {
    const HudWidgetDef& w = scene.hud.widgets[i];
    const std::string where = "hud widget #" + std::to_string(i + 1) + " (" + w.type + ")";
    const std::string base = !w.textKey.empty() ? w.textKey : w.text;
    checkTokens(w.text, where + " text", "warning", out);
    if (!w.textKey.empty()) {
      usedTextKeys.insert(w.textKey);
      checkTokens(w.textKey, where + " textKey", "warning", out);
    }
    if (w.visible == "title") hasTitleWidget = true;
    if (w.visible == "cleared") hasClearedWidget = true;
    if (w.type == "bar") {
      if (!isKnownToken(w.value)) addError(out, where + ": unknown bar 'value' token '" + w.value + "'");
      if (!isKnownToken(w.max)) addError(out, where + ": unknown bar 'max' token '" + w.max + "'");
    }
    if ((w.type == "text" || w.type == "button") && w.textKey.empty() && w.text.empty())
      addError(out, where + ": text is empty");
    if (w.type == "button") {
      const bool knownAction = w.action == "start" || w.action == "pause" || w.action == "resume" ||
                               w.action == "restart" || w.action == "quit" || w.action == "save" || w.action == "load";
      if (!knownAction) addError(out, where + ": button has unknown action '" + w.action + "'");
      if (w.visible == "always")
        addWarning(out, where + ": button is visible in all states (visible=\"always\"); usually it should be tied to a screen such as title/paused/cleared");
    }
    (void)base;
  }
  // Resolve every textKey against the locales that exist (missing -> warning, or error when no fallback text).
  for (size_t li = 0; li < locales.size(); ++li) {
    for (const HudWidgetDef& w : scene.hud.widgets) {
      if (w.textKey.empty()) continue;
      if (locales[li].find(w.textKey) == locales[li].end()) {
        if (w.text.empty())
          addError(out, "hud textKey '" + w.textKey + "' is missing in locales/" + localeNames[li] +
                            " and the widget has no fallback 'text'");
        else
          addWarning(out, "hud textKey '" + w.textKey + "' is missing in locales/" + localeNames[li] +
                              " (falls back to 'text')");
      }
    }
  }
  if (scene.titleScreen && !hasTitleWidget)
    addWarning(out, "flow.titleScreen is enabled but no HUD widget has visible=\"title\"");
  if (scene.titleScreen && !hasClearedWidget)
    addWarning(out, "scene has no HUD widget with visible=\"cleared\" (no clear banner will be shown)");

  // ------------------------------------------------------------ Audio
  if (scene.audio.master < 0.0f || scene.audio.master > 1.5f)
    addWarning(out, "audio.master is outside 0..1.5 (" + std::to_string(scene.audio.master) + ")");
  auto checkSfxName = [&](const std::string& name) {
    if (name != "collect" && name != "jump" && name != "clear" && name != "trigger")
      addWarning(out, "audio.sfx." + name + ": unknown event name (Game emits collect / jump / clear / trigger)");
  };
  if (!scene.audio.bgm.clip.empty()) {
    const std::string bp = resolveFile(rootDir, scene.audio.bgm.clip);
    if (bp.empty()) {
      addError(out, "audio.bgm.clip not found: " + scene.audio.bgm.clip);
    } else {
      int ch = 0, sr = 0, bits = 0;
      float dur = 0.0f;
      if (!inspectWav(bp, ch, sr, bits, dur))
        addError(out, "audio.bgm.clip is not a 16-bit PCM WAV (mono/stereo): " + scene.audio.bgm.clip);
      else if (dur < 0.2f)
        addWarning(out, "audio.bgm.clip is shorter than 0.2s (" + std::to_string(dur) + "s)");
    }
  }
  if (scene.audio.bgm.fade < 0.0f) addError(out, "audio.bgm.fade must be >= 0");
  if (scene.audio.bgm.volume < 0.0f || scene.audio.bgm.volume > 1.5f)
    addWarning(out, "audio.bgm.volume is outside 0..1.5");
  for (const AudioSfxDef& sf : scene.audio.sfx) {
    checkSfxName(sf.name);
    if (sf.volume < 0.0f || sf.volume > 1.5f) addWarning(out, "audio.sfx." + sf.name + ".volume is outside 0..1.5");
    if (sf.clip.empty()) {
      addWarning(out, "audio.sfx." + sf.name + " has an empty clip path");
      continue;
    }
    const std::string sp = resolveFile(rootDir, sf.clip);
    if (sp.empty()) {
      addError(out, "audio.sfx." + sf.name + ".clip not found: " + sf.clip);
    } else {
      int ch = 0, sr = 0, bits = 0;
      float dur = 0.0f;
      if (!inspectWav(sp, ch, sr, bits, dur))
        addError(out, "audio.sfx." + sf.name + ".clip is not a 16-bit PCM WAV: " + sf.clip);
      else if (ch < 1 || ch > 2)
        addError(out, "audio.sfx." + sf.name + ".clip must be mono or stereo: " + sf.clip);
    }
  }
  if (scene.audio.sfx.empty() && !scene.audio.bgm.clip.empty())
    addWarning(out, "audio has a BGM but no sfx entries");
  return out;
}

Json ValidationResult::toJson(const std::string& scenePath, const std::string& sceneName, bool strict) const {
  Json j = Json::makeObject();
  j.set("scene", Json::makeString(scenePath));
  j.set("sceneName", Json::makeString(sceneName));
  j.set("strict", Json::makeBool(strict));
  j.set("valid", Json::makeBool(errorCount == 0 && (!strict || warningCount == 0)));
  j.set("errorCount", Json::makeNumber(errorCount));
  j.set("warningCount", Json::makeNumber(warningCount));
  Json counts = Json::makeObject();
  counts.set("entities", Json::makeNumber(entityCount));
  counts.set("collectibles", Json::makeNumber(collectibleCount));
  counts.set("triggers", Json::makeNumber(triggerCount));
  counts.set("solids", Json::makeNumber(solidCount));
  counts.set("dynamics", Json::makeNumber(dynamicCount));
  counts.set("hudWidgets", Json::makeNumber(hudWidgetCount));
  counts.set("sfx", Json::makeNumber(sfxCount));
  counts.set("lights", Json::makeNumber(lightCount));
  j.set("counts", counts);
  Json arr = Json::makeArray();
  for (const ValidationIssue& is : issues) {
    Json io = Json::makeObject();
    io.set("severity", Json::makeString(is.severity));
    io.set("message", Json::makeString(is.message));
    arr.push(io);
  }
  j.set("issues", arr);
  return j;
}
