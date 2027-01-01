#include "scene.h"

#include "json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>

MeshKind meshFromString(const std::string& s) {
  if (s == "sphere") return MeshKind::Sphere;
  if (s == "cube") return MeshKind::Cube;
  if (s == "plane") return MeshKind::Plane;
  if (s == "diamond") return MeshKind::Diamond;
  throw std::runtime_error("scene: unknown mesh '" + s + "' (expected sphere, cube, plane or diamond)");
}

const char* meshToString(MeshKind kind) {
  switch (kind) {
    case MeshKind::Sphere: return "sphere";
    case MeshKind::Cube: return "cube";
    case MeshKind::Plane: return "plane";
    case MeshKind::Diamond: return "diamond";
  }
  return "cube";
}

const MeshKind* allMeshKinds(int& count) {
  static const MeshKind kinds[4] = {MeshKind::Sphere, MeshKind::Cube, MeshKind::Plane, MeshKind::Diamond};
  count = 4;
  return kinds;
}

void saveScene(const SceneDef& s, const std::string& path) {
  // Round float values to 6 significant digits so saved scenes stay clean and diff-friendly
  // (e.g. 0.95 instead of 0.949999988).
  auto num = [](float v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.6g", (double)v);
    return Json::makeNumber(std::strtod(buf, nullptr));
  };
  auto vec3Json = [&num](const Vec3& v) {
    Json a = Json::makeArray();
    a.push(num(v.x));
    a.push(num(v.y));
    a.push(num(v.z));
    return a;
  };
  auto color4Json = [&num](const Color4& c) {
    Json a = Json::makeArray();
    a.push(num(c.r));
    a.push(num(c.g));
    a.push(num(c.b));
    a.push(num(c.a));
    return a;
  };

  Json r = Json::makeObject();
  r.set("name", Json::makeString(s.name));
  r.set("arenaHalf", num(s.arenaHalf));
  r.set("seed", Json::makeNumber(s.seed));
  if (s.titleScreen || !s.nextScene.empty() || s.nextDelay != kNextSceneDelayDefault || !s.flowEvents.empty()) {
    Json fj = Json::makeObject();
    if (s.titleScreen) fj.set("titleScreen", Json::makeBool(true));
    if (!s.nextScene.empty()) fj.set("nextScene", Json::makeString(s.nextScene));
    if (s.nextDelay != kNextSceneDelayDefault) fj.set("nextDelay", num(s.nextDelay));
    if (!s.flowEvents.empty()) {
      Json ea = Json::makeArray();
      for (const FlowEventDef& fe : s.flowEvents) {
        Json ej = Json::makeObject();
        ej.set("when", Json::makeString(fe.when));
        ej.set("action", Json::makeString(fe.action));
        ej.set("target", Json::makeString(fe.target));
        if (!fe.sound.empty()) ej.set("sound", Json::makeString(fe.sound));
        if (!fe.clip.empty()) ej.set("clip", Json::makeString(fe.clip));
        if (fe.hasPos) ej.set("at", vec3Json(fe.pos));
        ea.push(ej);
      }
      fj.set("events", ea);
    }
    r.set("flow", fj);
  }

  Json c = Json::makeObject();
  c.set("mode", Json::makeString(s.camera.mode));
  c.set("distance", num(s.camera.distance));
  c.set("height", num(s.camera.height));
  c.set("lookY", num(s.camera.lookY));
  c.set("lookZ", num(s.camera.lookZ));
  c.set("fovDeg", num(s.camera.fovDeg));
  if (s.camera.yawDeg != 0.0f) c.set("yawDeg", num(s.camera.yawDeg));
  if (s.camera.pitchDeg != 18.0f) c.set("pitchDeg", num(s.camera.pitchDeg));
  if (s.camera.eyeHeight != 1.0f) c.set("eyeHeight", num(s.camera.eyeHeight));
  if (!s.camera.wallAvoid) c.set("wallAvoid", Json::makeBool(false));
  if (s.camera.orbitSpeedDeg != 9.0f) c.set("orbitSpeedDeg", num(s.camera.orbitSpeedDeg));
  r.set("camera", c);

  Json p = Json::makeObject();
  p.set("radius", num(s.player.radius));
  p.set("moveSpeed", num(s.player.moveSpeed));
  p.set("accel", num(s.player.accel));
  p.set("decel", num(s.player.decel));
  p.set("jumpSpeed", num(s.player.jumpSpeed));
  p.set("gravity", num(s.player.gravity));
  r.set("player", p);

  Json rd = Json::makeObject();
  rd.set("clearColor", vec3Json(s.render.clearColor));
  rd.set("fogColor", vec3Json(s.render.fogColor));
  rd.set("ambient", vec3Json(s.render.ambient));
  rd.set("sunDir", vec3Json(s.render.sunDir));
  if (s.render.sunColor.x != 1.0f || s.render.sunColor.y != 0.93f || s.render.sunColor.z != 0.80f)
    rd.set("sunColor", vec3Json(s.render.sunColor));
  if (s.render.sunIntensity != 3.0f) rd.set("sunIntensity", num(s.render.sunIntensity));
  rd.set("fogDensity", num(s.render.fogDensity));
  if (s.render.exposure != 1.0f) rd.set("exposure", num(s.render.exposure));
  if (s.render.saturation != 1.0f) rd.set("saturation", num(s.render.saturation));
  if (s.render.contrast != 1.0f) rd.set("contrast", num(s.render.contrast));
  if (!s.render.fxaa) rd.set("fxaa", Json::makeBool(false));
  if (s.render.bloom != 0.25f) rd.set("bloom", num(s.render.bloom));
  if (s.render.bloomThreshold != 0.85f) rd.set("bloomThreshold", num(s.render.bloomThreshold));
  if (s.render.anisotropy != 8) rd.set("anisotropy", Json::makeNumber(s.render.anisotropy));
  if (s.render.ao != 0.6f) rd.set("ao", num(s.render.ao));
  if (s.render.aoRadius != 0.8f) rd.set("aoRadius", num(s.render.aoRadius));
  if (s.render.environmentMap) rd.set("environmentMap", Json::makeBool(true));
  if (s.render.environmentIntensity != 1.0f) rd.set("environmentIntensity", num(s.render.environmentIntensity));
  if (s.render.autoExposure) rd.set("autoExposure", Json::makeBool(true));
  if (s.render.autoExposureSpeed != 1.5f) rd.set("autoExposureSpeed", num(s.render.autoExposureSpeed));
  if (s.render.autoExposureMin != 0.5f) rd.set("autoExposureMin", num(s.render.autoExposureMin));
  if (s.render.autoExposureMax != 2.0f) rd.set("autoExposureMax", num(s.render.autoExposureMax));
  if (s.render.autoExposureKey != 0.18f) rd.set("autoExposureKey", num(s.render.autoExposureKey));
  if (!s.render.lights.empty()) {
    Json la = Json::makeArray();
    for (const LightDef& l : s.render.lights) {
      Json lj = Json::makeObject();
      lj.set("type", Json::makeString(l.type));
      lj.set("pos", vec3Json(l.pos));
      lj.set("color", vec3Json(l.color));
      lj.set("intensity", num(l.intensity));
      lj.set("range", num(l.range));
      if (l.type == "spot") {
        lj.set("dir", vec3Json(l.dir));
        lj.set("innerConeDeg", num(l.innerConeDeg));
        lj.set("outerConeDeg", num(l.outerConeDeg));
      }
      la.push(lj);
    }
    rd.set("lights", la);
  }
  r.set("render", rd);

  if (!s.hud.widgets.empty()) {
    Json hj = Json::makeObject();
    Json wa = Json::makeArray();
    for (const HudWidgetDef& w : s.hud.widgets) {
      Json wj = Json::makeObject();
      wj.set("type", Json::makeString(w.type));
      wj.set("anchor", Json::makeString(w.anchor));
      Json pos = Json::makeArray();
      pos.push(num(w.posX));
      pos.push(num(w.posY));
      wj.set("pos", pos);
      if (w.type != "text") {
        Json sz = Json::makeArray();
        sz.push(num(w.width));
        sz.push(num(w.height));
        wj.set("size", sz);
      }
      if (!w.text.empty()) wj.set("text", Json::makeString(w.text));
      if (!w.textKey.empty()) wj.set("textKey", Json::makeString(w.textKey));
      if (w.type == "text" || w.type == "button") {
        wj.set("fontSize", num(w.fontSize));
        wj.set("align", Json::makeString(w.align));
        if (!w.shadow) wj.set("shadow", Json::makeBool(false));
      }
      wj.set("color", color4Json(w.color));
      if (w.type == "rect" || w.type == "bar") wj.set("background", color4Json(w.background));
      if (w.type == "bar") {
        wj.set("value", Json::makeString(w.value));
        wj.set("max", Json::makeString(w.max));
      }
      if (w.type == "button") {
        wj.set("action", Json::makeString(w.action));
        wj.set("textColor", color4Json(w.textColor));
        wj.set("hoverColor", color4Json(w.hoverColor));
      }
      if (w.visible != "always") wj.set("visible", Json::makeString(w.visible));
      wa.push(wj);
    }
    hj.set("widgets", wa);
    r.set("hud", hj);
  }

  if (!s.audio.bgm.clip.empty() || !s.audio.sfx.empty()) {
    Json aj = Json::makeObject();
    aj.set("master", num(s.audio.master));
    if (!s.audio.bgm.clip.empty()) {
      Json bj = Json::makeObject();
      bj.set("clip", Json::makeString(s.audio.bgm.clip));
      bj.set("volume", num(s.audio.bgm.volume));
      bj.set("fade", num(s.audio.bgm.fade));
      aj.set("bgm", bj);
    }
    if (!s.audio.sfx.empty()) {
      Json sj = Json::makeObject();
      for (const AudioSfxDef& sf : s.audio.sfx) {
        Json so = Json::makeObject();
        so.set("clip", Json::makeString(sf.clip));
        so.set("volume", num(sf.volume));
        sj.set(sf.name, so);
      }
      aj.set("sfx", sj);
    }
    r.set("audio", aj);
  }

  Json ents = Json::makeArray();
  for (const EntityDef& e : s.entities) {
    Json ej = Json::makeObject();
    ej.set("id", Json::makeString(e.id));
    ej.set("mesh", Json::makeString(meshToString(e.mesh)));
    if (!e.texture.empty()) ej.set("texture", Json::makeString(e.texture));
    if (!e.normalTexture.empty()) ej.set("normalTexture", Json::makeString(e.normalTexture));
    if (!e.ormTexture.empty()) ej.set("ormTexture", Json::makeString(e.ormTexture));
    if (!e.model.empty()) ej.set("model", Json::makeString(e.model));
    Json t = Json::makeObject();
    t.set("pos", vec3Json(e.pos));
    t.set("scale", vec3Json(e.scale));
    if (e.yawDeg != 0.0f) t.set("yawDeg", num(e.yawDeg));
    ej.set("transform", t);
    ej.set("color", vec3Json(e.color));
    ej.set("emissive", vec3Json(e.emissive));
    if (e.emissiveIntensity != 1.0f) ej.set("emissiveIntensity", num(e.emissiveIntensity));
    if (e.metallic != 0.0f) ej.set("metallic", num(e.metallic));
    if (e.roughness != 0.5f) ej.set("roughness", num(e.roughness));
    if (e.opacity != 1.0f) ej.set("opacity", num(e.opacity));
    if (e.grid) ej.set("grid", Json::makeBool(true));
    if (e.solid) ej.set("solid", Json::makeBool(true));
    if (e.dynamic) {
      Json b = Json::makeObject();
      b.set("radius", num(e.radius));
      b.set("velocity", vec3Json(e.velocity));
      b.set("restitution", num(e.restitution));
      b.set("gravity", num(e.gravity));
      ej.set("body", b);
    }
    if (e.collectible) {
      Json cc = Json::makeObject();
      cc.set("radius", num(e.collectRadius));
      ej.set("collectible", cc);
    }
    if (e.trigger) {
      Json tr = Json::makeObject();
      tr.set("radius", num(e.triggerRadius));
      ej.set("trigger", tr);
    }
    if (!e.active) ej.set("active", Json::makeBool(false));
    if (e.emitter) {
      Json em = Json::makeObject();
      em.set("rate", num(e.emitRate));
      em.set("life", num(e.emitLife));
      em.set("speed", num(e.emitSpeed));
      em.set("size", num(e.emitSize));
      em.set("rise", num(e.emitRise));
      em.set("radius", num(e.emitRadius));
      if (e.emitGravity != 0.0f) em.set("gravity", num(e.emitGravity));
      if (e.emitDrag != 0.0f) em.set("drag", num(e.emitDrag));
      if (!e.emitTexture.empty()) em.set("texture", Json::makeString(e.emitTexture));
      if (e.emitFadeIn != kEmitFadeInDefault) em.set("fadeIn", num(e.emitFadeIn));
      if (e.emitSoftDistance != kEmitSoftDistanceDefault) em.set("softDistance", num(e.emitSoftDistance));
      ej.set("emitter", em);
    }
    if (e.bobAmp != 0.0f || e.bobFreq != 0.0f || e.spinSpeed != 0.0f) {
      Json m = Json::makeObject();
      m.set("bobAmp", num(e.bobAmp));
      m.set("bobFreq", num(e.bobFreq));
      m.set("spin", num(e.spinSpeed));
      ej.set("motion", m);
    }
    if (e.anim) {
      Json an = Json::makeObject();
      an.set("clip", Json::makeString(e.animClip));
      if (!e.animLoop) an.set("loop", Json::makeBool(false));
      if (e.animSpeed != 1.0f) an.set("speed", num(e.animSpeed));
      if (e.animStart != 0.0f) an.set("start", num(e.animStart));
      if (e.animFade != 0.0f) an.set("fade", num(e.animFade));
      if (!e.animMoveClip.empty()) an.set("moveClip", Json::makeString(e.animMoveClip));
      if (e.animMoveThreshold != kAnimMoveThresholdDefault) an.set("moveThreshold", num(e.animMoveThreshold));
      ej.set("anim", an);
    }
    ents.push(ej);
  }
  r.set("entities", ents);

  std::ofstream f(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
  if (!f) throw std::runtime_error("cannot write scene file: " + path);
  f << r.dump(2) << "\n";
  f.flush();
  if (!f) throw std::runtime_error("failed while writing scene file: " + path);
}

namespace {

Vec3 readVec3(const Json& parent, const char* key, const Vec3& def) {
  if (!parent.has(key)) return def;
  const Json& j = parent.at(key);
  if (!j.isArray() || j.size() != 3)
    throw std::runtime_error(std::string("scene: '") + key + "' must be an array of 3 numbers");
  for (size_t i = 0; i < 3; ++i) {
    if (!j[i].isNumber())
      throw std::runtime_error(std::string("scene: '") + key + "' must contain only numbers");
  }
  return Vec3(j[0].f(0.0f), j[1].f(0.0f), j[2].f(0.0f));
}

float readNum(const Json& obj, const char* key, float def) {
  if (!obj.has(key)) return def;
  const Json& j = obj.at(key);
  if (!j.isNumber()) throw std::runtime_error(std::string("scene: '") + key + "' must be a number");
  return j.f(def);
}

Color4 readColor4(const Json& obj, const char* key, const Color4& def) {
  if (!obj.has(key)) return def;
  const Json& j = obj.at(key);
  if (!j.isArray() || (j.size() != 3 && j.size() != 4))
    throw std::runtime_error(std::string("scene: '") + key + "' must be an array of 3 or 4 numbers [r,g,b,a]");
  for (size_t i = 0; i < j.size(); ++i) {
    if (!j[i].isNumber())
      throw std::runtime_error(std::string("scene: '") + key + "' must contain only numbers");
  }
  Color4 c;
  c.r = j[0].f(1.0f);
  c.g = j[1].f(1.0f);
  c.b = j[2].f(1.0f);
  c.a = j.size() == 4 ? j[3].f(1.0f) : 1.0f;
  return c;
}

void readPair(const Json& obj, const char* key, float& a, float& b, bool required) {
  if (!obj.has(key)) {
    if (required) throw std::runtime_error(std::string("scene: hud widget is missing '") + key + "'");
    return;
  }
  const Json& j = obj.at(key);
  if (!j.isArray() || j.size() != 2 || !j[0].isNumber() || !j[1].isNumber())
    throw std::runtime_error(std::string("scene: hud '") + key + "' must be an array of 2 numbers");
  a = j[0].f(0.0f);
  b = j[1].f(0.0f);
}

}  // namespace

SceneDef loadScene(const std::string& path) {
  Json root = Json::parseFile(path);
  if (!root.isObject()) throw std::runtime_error("scene: top-level value must be an object");

  SceneDef s;
  if (root.has("name")) {
    if (!root.at("name").isString()) throw std::runtime_error("scene: 'name' must be a string");
    s.name = root.at("name").string("Untitled");
  }
  s.arenaHalf = readNum(root, "arenaHalf", s.arenaHalf);
  if (s.arenaHalf < 2.0f) throw std::runtime_error("scene: 'arenaHalf' must be >= 2");
  s.seed = (int)readNum(root, "seed", (float)s.seed);
  if (root.has("flow")) {
    const Json& fl = root.at("flow");
    if (!fl.isObject()) throw std::runtime_error("scene: 'flow' must be an object");
    if (fl.has("titleScreen")) s.titleScreen = fl.at("titleScreen").boolean(false);
    if (fl.has("nextScene")) {
      if (!fl.at("nextScene").isString()) throw std::runtime_error("scene: 'flow.nextScene' must be a string");
      s.nextScene = fl.at("nextScene").string("");
    }
    if (fl.has("nextDelay")) {
      if (!fl.at("nextDelay").isNumber()) throw std::runtime_error("scene: 'flow.nextDelay' must be a number");
      s.nextDelay = fl.at("nextDelay").f(kNextSceneDelayDefault);
      if (!std::isfinite(s.nextDelay) || s.nextDelay < kNextSceneDelayMin || s.nextDelay > kNextSceneDelayMax)
        throw std::runtime_error("scene: 'flow.nextDelay' must be in 0..60 seconds");
    }
    if (fl.has("events")) {
      const Json& arr = fl.at("events");
      if (!arr.isArray()) throw std::runtime_error("scene: 'flow.events' must be an array");
      int ei = 0;
      for (const Json& fej : arr.arrayValue) {
        ei++;
        const std::string where = "scene: flow.events #" + std::to_string(ei) + ": ";
        if (!fej.isObject()) throw std::runtime_error(where + "must be an object");
        FlowEventDef fe;
        if (!fej.has("when") || !fej.at("when").isString())
          throw std::runtime_error(where + "'when' must be a string");
        if (!fej.has("action") || !fej.at("action").isString())
          throw std::runtime_error(where + "'action' must be a string");
        if (!fej.has("target") || !fej.at("target").isString())
          throw std::runtime_error(where + "'target' must be a string");
        fe.when = fej.at("when").string("");
        fe.action = fej.at("action").string("");
        fe.target = fej.at("target").string("");
        if (fe.target.empty()) throw std::runtime_error(where + "'target' must not be empty");
        auto numericAfter = [&](const char* prefix, double& out) -> bool {
          const std::string p(prefix);
          if (fe.when.rfind(p, 0) != 0) return false;
          const std::string num = fe.when.substr(p.size());
          if (num.empty()) return false;
          char* end = nullptr;
          out = std::strtod(num.c_str(), &end);
          return end != nullptr && *end == '\0' && std::isfinite(out) && out >= 0.0;
        };
        bool whenOk = false;
        double num = 0.0;
        if (fe.when == "cleared") {
          whenOk = true;
        } else if (numericAfter("time:", num) || numericAfter("frame:", num) || numericAfter("collected:", num)) {
          whenOk = true;
        } else if (fe.when.rfind("trigger:", 0) == 0) {
          const size_t colon = fe.when.rfind(':');
          if (colon != std::string::npos && colon > 8) {
            const std::string id = fe.when.substr(8, colon - 8);
            const std::string phase = fe.when.substr(colon + 1);
            whenOk = !id.empty() && (phase == "enter" || phase == "exit");
          }
        }
        if (!whenOk)
          throw std::runtime_error(where + "unsupported 'when' expression '" + fe.when +
                                   "' (expected cleared, time:<s>, frame:<n>, collected:<n>, trigger:<entityId>:enter|exit)");
        if (fe.action != "activate" && fe.action != "deactivate" && fe.action != "spawn" && fe.action != "sound" &&
            fe.action != "anim")
          throw std::runtime_error(where + "unknown action '" + fe.action +
                                   "' (expected activate, deactivate, spawn, sound or anim)");
        if (fej.has("sound")) {
          if (!fej.at("sound").isString()) throw std::runtime_error(where + "'sound' must be a string");
          fe.sound = fej.at("sound").string("");
        }
        if (fe.action == "sound" && fe.sound.empty())
          throw std::runtime_error(where + "action 'sound' requires a non-empty 'sound' SFX name");
        if (fej.has("clip")) {
          if (!fej.at("clip").isString()) throw std::runtime_error(where + "'clip' must be a string");
          fe.clip = fej.at("clip").string("");
          if (fe.clip.empty()) throw std::runtime_error(where + "'clip' must not be empty");
        }
        if (fe.action == "anim" && fe.clip.empty())
          throw std::runtime_error(where + "action 'anim' requires 'clip'");
        if (fe.action != "anim" && !fe.clip.empty())
          throw std::runtime_error(where + "'clip' is only valid with action 'anim'");
        if (fej.has("at")) {
          fe.pos = readVec3(fej, "at", Vec3());
          fe.hasPos = true;
        }
        s.flowEvents.push_back(std::move(fe));
      }
    }
  }

  if (root.has("camera")) {
      const Json& c = root.at("camera");
      if (!c.isObject()) throw std::runtime_error("scene: 'camera' must be an object");
      if (c.has("mode")) {
        if (!c.at("mode").isString()) throw std::runtime_error("scene: 'camera.mode' must be a string");
        s.camera.mode = c.at("mode").string("follow");
        if (s.camera.mode != "follow" && s.camera.mode != "thirdPerson" && s.camera.mode != "firstPerson" &&
            s.camera.mode != "orbit")
          throw std::runtime_error("scene: unknown camera mode '" + s.camera.mode +
                                   "' (expected follow, thirdPerson, firstPerson or orbit)");
      }
      s.camera.distance = readNum(c, "distance", s.camera.distance);
      s.camera.height = readNum(c, "height", s.camera.height);
      s.camera.lookY = readNum(c, "lookY", s.camera.lookY);
      s.camera.lookZ = readNum(c, "lookZ", s.camera.lookZ);
      s.camera.fovDeg = readNum(c, "fovDeg", s.camera.fovDeg);
      s.camera.yawDeg = readNum(c, "yawDeg", s.camera.yawDeg);
      s.camera.pitchDeg = readNum(c, "pitchDeg", s.camera.pitchDeg);
      s.camera.eyeHeight = readNum(c, "eyeHeight", s.camera.eyeHeight);
      if (c.has("wallAvoid")) s.camera.wallAvoid = c.at("wallAvoid").boolean(true);
      s.camera.orbitSpeedDeg = readNum(c, "orbitSpeedDeg", s.camera.orbitSpeedDeg);
    }

  if (root.has("player")) {
    const Json& c = root.at("player");
    if (!c.isObject()) throw std::runtime_error("scene: 'player' must be an object");
    s.player.radius = readNum(c, "radius", s.player.radius);
    s.player.moveSpeed = readNum(c, "moveSpeed", s.player.moveSpeed);
    s.player.accel = readNum(c, "accel", s.player.accel);
    s.player.decel = readNum(c, "decel", s.player.decel);
    s.player.jumpSpeed = readNum(c, "jumpSpeed", s.player.jumpSpeed);
    s.player.gravity = readNum(c, "gravity", s.player.gravity);
  }

  if (root.has("render")) {
    const Json& c = root.at("render");
    if (!c.isObject()) throw std::runtime_error("scene: 'render' must be an object");
    s.render.clearColor = readVec3(c, "clearColor", s.render.clearColor);
    s.render.fogColor = readVec3(c, "fogColor", s.render.fogColor);
    s.render.ambient = readVec3(c, "ambient", s.render.ambient);
    s.render.sunDir = readVec3(c, "sunDir", s.render.sunDir);
    s.render.sunColor = readVec3(c, "sunColor", s.render.sunColor);
    s.render.sunIntensity = readNum(c, "sunIntensity", s.render.sunIntensity);
    if (s.render.sunColor.x < 0.0f || s.render.sunColor.y < 0.0f || s.render.sunColor.z < 0.0f || s.render.sunColor.x > 4.0f ||
        s.render.sunColor.y > 4.0f || s.render.sunColor.z > 4.0f)
      throw std::runtime_error("scene: 'render.sunColor' components must be in 0..4");
    if (s.render.sunIntensity < 0.0f || s.render.sunIntensity > 20.0f)
      throw std::runtime_error("scene: 'render.sunIntensity' must be in 0..20");
    s.render.fogDensity = readNum(c, "fogDensity", s.render.fogDensity);
    s.render.exposure = readNum(c, "exposure", s.render.exposure);
    s.render.saturation = readNum(c, "saturation", s.render.saturation);
    s.render.contrast = readNum(c, "contrast", s.render.contrast);
    if (s.render.exposure < 0.1f || s.render.exposure > 4.0f)
      throw std::runtime_error("scene: 'render.exposure' must be in 0.1..4");
    if (s.render.saturation < 0.0f || s.render.saturation > 2.0f)
      throw std::runtime_error("scene: 'render.saturation' must be in 0..2");
    if (s.render.contrast < 0.5f || s.render.contrast > 2.0f)
      throw std::runtime_error("scene: 'render.contrast' must be in 0.5..2");
    if (c.has("fxaa")) {
      if (!c.at("fxaa").isBool()) throw std::runtime_error("scene: 'render.fxaa' must be a boolean");
      s.render.fxaa = c.at("fxaa").boolean(true);
    }
    s.render.bloom = readNum(c, "bloom", s.render.bloom);
    s.render.bloomThreshold = readNum(c, "bloomThreshold", s.render.bloomThreshold);
    if (s.render.bloom < 0.0f || s.render.bloom > 3.0f)
      throw std::runtime_error("scene: 'render.bloom' must be in 0..3");
    if (s.render.bloomThreshold < 0.0f || s.render.bloomThreshold > 1.5f)
      throw std::runtime_error("scene: 'render.bloomThreshold' must be in 0..1.5");
    {
      const float an = readNum(c, "anisotropy", static_cast<float>(s.render.anisotropy));
      if (an < 1.0f || an > 16.0f || an != std::floor(an))
        throw std::runtime_error("scene: 'render.anisotropy' must be an integer in 1..16");
      s.render.anisotropy = static_cast<int>(an);
    }
    s.render.ao = readNum(c, "ao", s.render.ao);
    s.render.aoRadius = readNum(c, "aoRadius", s.render.aoRadius);
    if (c.has("environmentMap")) {
      if (!c.at("environmentMap").isBool()) throw std::runtime_error("scene: 'render.environmentMap' must be a boolean");
      s.render.environmentMap = c.at("environmentMap").boolean(false);
    }
    s.render.environmentIntensity = readNum(c, "environmentIntensity", s.render.environmentIntensity);
    if (s.render.ao < 0.0f || s.render.ao > 1.0f) throw std::runtime_error("scene: 'render.ao' must be in 0..1");
    if (s.render.aoRadius < 0.05f || s.render.aoRadius > 4.0f)
      throw std::runtime_error("scene: 'render.aoRadius' must be in 0.05..4");
    if (s.render.environmentIntensity < 0.0f || s.render.environmentIntensity > 4.0f)
      throw std::runtime_error("scene: 'render.environmentIntensity' must be in 0..4");
    if (c.has("autoExposure")) {
      if (!c.at("autoExposure").isBool()) throw std::runtime_error("scene: 'render.autoExposure' must be a boolean");
      s.render.autoExposure = c.at("autoExposure").boolean(false);
    }
    s.render.autoExposureSpeed = readNum(c, "autoExposureSpeed", s.render.autoExposureSpeed);
    s.render.autoExposureMin = readNum(c, "autoExposureMin", s.render.autoExposureMin);
    s.render.autoExposureMax = readNum(c, "autoExposureMax", s.render.autoExposureMax);
    s.render.autoExposureKey = readNum(c, "autoExposureKey", s.render.autoExposureKey);
    if (!std::isfinite(s.render.autoExposureSpeed) || s.render.autoExposureSpeed < 0.0f ||
        s.render.autoExposureSpeed > kAutoExposureSpeedMax)
      throw std::runtime_error("scene: 'render.autoExposureSpeed' must be in 0..10");
    if (!std::isfinite(s.render.autoExposureMin) || s.render.autoExposureMin < kAutoExposureMinLo ||
        s.render.autoExposureMin > kAutoExposureMinHi)
      throw std::runtime_error("scene: 'render.autoExposureMin' must be in 0.05..4");
    if (!std::isfinite(s.render.autoExposureMax) || s.render.autoExposureMax < kAutoExposureMaxLo ||
        s.render.autoExposureMax > kAutoExposureMaxHi)
      throw std::runtime_error("scene: 'render.autoExposureMax' must be in 0.1..8");
    if (s.render.autoExposureMin > s.render.autoExposureMax)
      throw std::runtime_error("scene: 'render.autoExposureMin' must be <= 'render.autoExposureMax'");
    if (!std::isfinite(s.render.autoExposureKey) || s.render.autoExposureKey < kAutoExposureKeyLo ||
        s.render.autoExposureKey > kAutoExposureKeyHi)
      throw std::runtime_error("scene: 'render.autoExposureKey' must be in 0.01..2");
    if (c.has("lights")) {
      const Json& la = c.at("lights");
      if (!la.isArray()) throw std::runtime_error("scene: 'render.lights' must be an array");
      int li = 0;
      for (const Json& lj : la.arrayValue) {
        li++;
        const std::string where = "scene: render.lights #" + std::to_string(li) + ": ";
        if (!lj.isObject()) throw std::runtime_error(where + "must be an object");
        LightDef l;
        if (lj.has("type")) {
          if (!lj.at("type").isString()) throw std::runtime_error(where + "'type' must be a string");
          l.type = lj.at("type").string("point");
          if (l.type != "point" && l.type != "spot")
            throw std::runtime_error(where + "unknown type '" + l.type + "' (expected point or spot)");
        }
        l.pos = readVec3(lj, "pos", l.pos);
        l.color = readVec3(lj, "color", l.color);
        l.intensity = readNum(lj, "intensity", l.intensity);
        l.range = readNum(lj, "range", l.range);
        if (!(l.range > 0.0f)) throw std::runtime_error(where + "'range' must be > 0");
        if (l.intensity < 0.0f) throw std::runtime_error(where + "'intensity' must be >= 0");
        if (l.type == "spot") {
          l.dir = readVec3(lj, "dir", l.dir);
          l.innerConeDeg = readNum(lj, "innerConeDeg", l.innerConeDeg);
          l.outerConeDeg = readNum(lj, "outerConeDeg", l.outerConeDeg);
          if (l.innerConeDeg < 0.0f || l.outerConeDeg <= l.innerConeDeg || l.outerConeDeg > 89.0f)
            throw std::runtime_error(where + "cones must satisfy 0 <= innerConeDeg < outerConeDeg <= 89");
        }
        s.render.lights.push_back(std::move(l));
      }
    }
  }

  if (root.has("audio")) {
    const Json& aj = root.at("audio");
    if (!aj.isObject()) throw std::runtime_error("scene: 'audio' must be an object");
    s.audio.master = readNum(aj, "master", s.audio.master);
    if (aj.has("bgm")) {
      const Json& b = aj.at("bgm");
      if (!b.isObject()) throw std::runtime_error("scene: 'audio.bgm' must be an object");
      if (b.has("clip")) {
        if (!b.at("clip").isString()) throw std::runtime_error("scene: 'audio.bgm.clip' must be a string");
        s.audio.bgm.clip = b.at("clip").string("");
      }
      s.audio.bgm.volume = readNum(b, "volume", s.audio.bgm.volume);
      s.audio.bgm.fade = readNum(b, "fade", s.audio.bgm.fade);
    }
    if (aj.has("sfx")) {
      const Json& sf = aj.at("sfx");
      if (!sf.isObject()) throw std::runtime_error("scene: 'audio.sfx' must be an object");
      for (const auto& kv : sf.objectValue) {
        if (!kv.second.isObject())
          throw std::runtime_error("scene: 'audio.sfx." + kv.first + "' must be an object");
        AudioSfxDef d;
        d.name = kv.first;
        if (kv.second.has("clip")) {
          if (!kv.second.at("clip").isString())
            throw std::runtime_error("scene: 'audio.sfx." + kv.first + ".clip' must be a string");
          d.clip = kv.second.at("clip").string("");
        }
        d.volume = readNum(kv.second, "volume", d.volume);
        s.audio.sfx.push_back(std::move(d));
      }
    }
  }

  if (root.has("hud")) {
    const Json& hroot = root.at("hud");
    const Json* arr = nullptr;
    if (hroot.isArray()) {
      arr = &hroot;
    } else if (hroot.isObject() && hroot.has("widgets") && hroot.at("widgets").isArray()) {
      arr = &hroot.at("widgets");
    } else {
      throw std::runtime_error("scene: 'hud' must be an array or an object with a 'widgets' array");
    }
    int wi = 0;
    for (const Json& wj : arr->arrayValue) {
      wi++;
      const std::string where = "scene: hud widget #" + std::to_string(wi) + ": ";
      if (!wj.isObject()) throw std::runtime_error(where + "must be an object");
      HudWidgetDef w;
      if (wj.has("type")) {
        if (!wj.at("type").isString()) throw std::runtime_error(where + "'type' must be a string");
        w.type = wj.at("type").string("text");
      }
      if (w.type != "text" && w.type != "rect" && w.type != "bar" && w.type != "button")
        throw std::runtime_error(where + "unknown type '" + w.type + "' (expected text, rect, bar or button)");
      if (wj.has("anchor")) {
        if (!wj.at("anchor").isString()) throw std::runtime_error(where + "'anchor' must be a string");
        w.anchor = wj.at("anchor").string("topLeft");
      }
      if (w.anchor != "topLeft" && w.anchor != "topCenter" && w.anchor != "topRight" && w.anchor != "center" &&
          w.anchor != "bottomLeft" && w.anchor != "bottomCenter" && w.anchor != "bottomRight")
        throw std::runtime_error(where + "unknown anchor '" + w.anchor + "'");
      readPair(wj, "pos", w.posX, w.posY, true);
      if (wj.has("size")) {
        float ww = w.width;
        float hh = w.height;
        readPair(wj, "size", ww, hh, true);
        w.width = ww;
        w.height = hh;
      }
      if (wj.has("text")) {
        if (!wj.at("text").isString()) throw std::runtime_error(where + "'text' must be a string");
        w.text = wj.at("text").string("");
      }
      if (wj.has("textKey")) {
        if (!wj.at("textKey").isString()) throw std::runtime_error(where + "'textKey' must be a string");
        w.textKey = wj.at("textKey").string("");
      }
      if (wj.has("fontSize")) {
        if (!wj.at("fontSize").isNumber()) throw std::runtime_error(where + "'fontSize' must be a number");
        w.fontSize = wj.at("fontSize").f(22.0f);
        if (w.fontSize < 6.0f || w.fontSize > 200.0f) throw std::runtime_error(where + "'fontSize' out of range (6..200)");
      }
      if (wj.has("align")) {
        if (!wj.at("align").isString()) throw std::runtime_error(where + "'align' must be a string");
        w.align = wj.at("align").string("left");
        if (w.align != "left" && w.align != "center" && w.align != "right")
          throw std::runtime_error(where + "unknown align '" + w.align + "' (expected left, center or right)");
      }
      w.color = readColor4(wj, "color", w.color);
      w.background = readColor4(wj, "background", w.background);
      w.textColor = readColor4(wj, "textColor", w.textColor);
      w.hoverColor = readColor4(wj, "hoverColor", w.hoverColor);
      if (wj.has("action")) {
        if (!wj.at("action").isString()) throw std::runtime_error(where + "'action' must be a string");
        w.action = wj.at("action").string("");
      }
      if (w.type == "button") {
        const bool knownAction = w.action == "start" || w.action == "pause" || w.action == "resume" ||
                                 w.action == "restart" || w.action == "quit" || w.action == "save" || w.action == "load";
        if (!knownAction)
          throw std::runtime_error(where + "button has unknown action '" + w.action +
                                   "' (expected start, pause, resume, restart, quit, save or load)");
      }
      if (wj.has("value")) {
        if (!wj.at("value").isString()) throw std::runtime_error(where + "'value' must be a string");
        w.value = wj.at("value").string("collected");
      }
      if (wj.has("max")) {
        if (!wj.at("max").isString()) throw std::runtime_error(where + "'max' must be a string");
        w.max = wj.at("max").string("total");
      }
      if (wj.has("visible")) {
        if (!wj.at("visible").isString()) throw std::runtime_error(where + "'visible' must be a string");
        w.visible = wj.at("visible").string("always");
        if (w.visible != "always" && w.visible != "playing" && w.visible != "cleared" && w.visible != "notCleared" &&
            w.visible != "paused" && w.visible != "title")
          throw std::runtime_error(where + "unknown visible condition '" + w.visible + "'");
      }
      if (wj.has("shadow")) w.shadow = wj.at("shadow").boolean(true);
      if (w.type != "text" && (w.width <= 0.0f || w.height <= 0.0f))
        throw std::runtime_error(where + "size must be positive");
      if ((w.type == "text" || w.type == "button") && w.text.empty() && w.textKey.empty())
        throw std::runtime_error(where + "text/button widget needs 'text' or 'textKey'");
      s.hud.widgets.push_back(std::move(w));
    }
  }

  if (!root.has("entities") || !root.at("entities").isArray())
    throw std::runtime_error("scene: 'entities' must be an array");

  int index = 0;
  for (const Json& ej : root.at("entities").arrayValue) {
    index++;
    if (!ej.isObject()) throw std::runtime_error("scene: each entity must be an object");
    EntityDef e;
    e.id = ej.has("id") ? ej.at("id").string("") : "";
    if (e.id.empty()) e.id = "entity_" + std::to_string(index);
    if (ej.has("texture")) {
      if (!ej.at("texture").isString()) throw std::runtime_error("scene: entity '" + e.id + "' has a non-string 'texture'");
      e.texture = ej.at("texture").string("");
    }
    if (ej.has("normalTexture")) {
      if (!ej.at("normalTexture").isString())
        throw std::runtime_error("scene: entity '" + e.id + "' has a non-string 'normalTexture'");
      e.normalTexture = ej.at("normalTexture").string("");
    }
    if (ej.has("ormTexture")) {
      if (!ej.at("ormTexture").isString())
        throw std::runtime_error("scene: entity '" + e.id + "' has a non-string 'ormTexture'");
      e.ormTexture = ej.at("ormTexture").string("");
    }
    if (ej.has("model")) {
      if (!ej.at("model").isString()) throw std::runtime_error("scene: entity '" + e.id + "' has a non-string 'model'");
      e.model = ej.at("model").string("");
    }
    if (ej.has("mesh")) {
      if (!ej.at("mesh").isString()) throw std::runtime_error("scene: entity '" + e.id + "' has a non-string 'mesh'");
      e.mesh = meshFromString(ej.at("mesh").string(""));
    } else if (e.model.empty()) {
      throw std::runtime_error("scene: entity '" + e.id + "' is missing 'mesh'");
    }

    if (ej.has("transform")) {
      const Json& t = ej.at("transform");
      if (!t.isObject()) throw std::runtime_error("scene: entity '" + e.id + "' transform must be an object");
      e.pos = readVec3(t, "pos", e.pos);
      e.scale = readVec3(t, "scale", e.scale);
      e.yawDeg = readNum(t, "yawDeg", e.yawDeg);
    }
    e.color = readVec3(ej, "color", e.color);
    e.emissive = readVec3(ej, "emissive", e.emissive);
    if (ej.has("emissiveIntensity")) {
      if (!ej.at("emissiveIntensity").isNumber())
        throw std::runtime_error("scene: entity '" + e.id + "' emissiveIntensity must be a number");
      e.emissiveIntensity = ej.at("emissiveIntensity").f(1.0f);
      if (e.emissiveIntensity < 0.0f || e.emissiveIntensity > 20.0f)
        throw std::runtime_error("scene: entity '" + e.id + "' emissiveIntensity must be in 0..20");
    }
    if (ej.has("metallic")) {
      if (!ej.at("metallic").isNumber()) throw std::runtime_error("scene: entity '" + e.id + "' metallic must be a number");
      e.metallic = ej.at("metallic").f(0.0f);
      if (e.metallic < 0.0f || e.metallic > 1.0f)
        throw std::runtime_error("scene: entity '" + e.id + "' metallic must be in 0..1");
    }
    if (ej.has("roughness")) {
      if (!ej.at("roughness").isNumber()) throw std::runtime_error("scene: entity '" + e.id + "' roughness must be a number");
      e.roughness = ej.at("roughness").f(0.5f);
      if (e.roughness < 0.0f || e.roughness > 1.0f)
        throw std::runtime_error("scene: entity '" + e.id + "' roughness must be in 0..1");
    }
    if (ej.has("opacity")) {
      if (!ej.at("opacity").isNumber()) throw std::runtime_error("scene: entity '" + e.id + "' opacity must be a number");
      e.opacity = ej.at("opacity").f(1.0f);
      if (e.opacity < 0.0f || e.opacity > 1.0f)
        throw std::runtime_error("scene: entity '" + e.id + "' opacity must be in 0..1");
    }
    if (ej.has("grid")) e.grid = ej.at("grid").boolean(false);
    if (ej.has("solid")) e.solid = ej.at("solid").boolean(false);

    if (ej.has("body")) {
      const Json& b = ej.at("body");
      if (!b.isObject()) throw std::runtime_error("scene: entity '" + e.id + "' body must be an object");
      e.dynamic = b.has("dynamic") ? b.at("dynamic").boolean(true) : true;
      e.radius = readNum(b, "radius", e.radius);
      e.restitution = readNum(b, "restitution", e.restitution);
      e.gravity = readNum(b, "gravity", e.gravity);
      e.velocity = readVec3(b, "velocity", e.velocity);
      if (e.radius <= 0.0f) throw std::runtime_error("scene: entity '" + e.id + "' body radius must be > 0");
    }

    if (ej.has("collectible")) {
      const Json& c = ej.at("collectible");
      if (!c.isObject()) throw std::runtime_error("scene: entity '" + e.id + "' collectible must be an object");
      e.collectible = true;
      e.collectRadius = readNum(c, "radius", e.collectRadius);
      if (e.collectRadius <= 0.0f) throw std::runtime_error("scene: entity '" + e.id + "' collectible radius must be > 0");
    }

    if (ej.has("emitter")) {
      const Json& em = ej.at("emitter");
      if (!em.isObject()) throw std::runtime_error("scene: entity '" + e.id + "' emitter must be an object");
      e.emitter = true;
      e.emitRate = readNum(em, "rate", e.emitRate);
      e.emitLife = readNum(em, "life", e.emitLife);
      e.emitSpeed = readNum(em, "speed", e.emitSpeed);
      e.emitSize = readNum(em, "size", e.emitSize);
      e.emitRise = readNum(em, "rise", e.emitRise);
      e.emitRadius = readNum(em, "radius", e.emitRadius);
      e.emitGravity = readNum(em, "gravity", e.emitGravity);
      e.emitDrag = readNum(em, "drag", e.emitDrag);
      if (em.has("texture")) {
        if (!em.at("texture").isString())
          throw std::runtime_error("scene: entity '" + e.id + "' emitter.texture must be a string");
        e.emitTexture = em.at("texture").string("");
      }
      e.emitFadeIn = readNum(em, "fadeIn", e.emitFadeIn);
      if (!(e.emitFadeIn >= 0.0f) || e.emitFadeIn > kEmitFadeInMax)
        throw std::runtime_error("scene: entity '" + e.id + "' emitter.fadeIn must be in 0..2");
      e.emitSoftDistance = readNum(em, "softDistance", e.emitSoftDistance);
      if (!(e.emitSoftDistance >= 0.0f) || e.emitSoftDistance > kEmitSoftDistanceMax)
        throw std::runtime_error("scene: entity '" + e.id + "' emitter.softDistance must be in 0..5");
      if (e.emitGravity < -30.0f || e.emitGravity > 30.0f)
        throw std::runtime_error("scene: entity '" + e.id + "' emitter.gravity must be in -30..30");
      if (e.emitDrag < 0.0f || e.emitDrag > 10.0f)
        throw std::runtime_error("scene: entity '" + e.id + "' emitter.drag must be in 0..10");
      if (!(e.emitRate > 0.0f)) throw std::runtime_error("scene: entity '" + e.id + "' emitter.rate must be > 0");
      if (!(e.emitLife > 0.0f)) throw std::runtime_error("scene: entity '" + e.id + "' emitter.life must be > 0");
      if (e.emitSpeed < 0.0f) throw std::runtime_error("scene: entity '" + e.id + "' emitter.speed must be >= 0");
      if (!(e.emitSize > 0.0f)) throw std::runtime_error("scene: entity '" + e.id + "' emitter.size must be > 0");
      if (e.emitRadius < 0.0f) throw std::runtime_error("scene: entity '" + e.id + "' emitter.radius must be >= 0");
    }

    if (ej.has("motion")) {
      const Json& m = ej.at("motion");
      if (!m.isObject()) throw std::runtime_error("scene: entity '" + e.id + "' motion must be an object");
      e.bobAmp = readNum(m, "bobAmp", 0.0f);
      e.bobFreq = readNum(m, "bobFreq", 0.0f);
      e.spinSpeed = readNum(m, "spin", 0.0f);
    }

    if (ej.has("anim")) {
      const Json& an = ej.at("anim");
      if (!an.isObject()) throw std::runtime_error("scene: entity '" + e.id + "' anim must be an object");
      e.anim = true;
      if (!an.has("clip")) throw std::runtime_error("scene: entity '" + e.id + "' anim.clip is required");
      if (!an.at("clip").isString())
        throw std::runtime_error("scene: entity '" + e.id + "' anim.clip must be a string");
      e.animClip = an.at("clip").string("");
      if (e.animClip.empty())
        throw std::runtime_error("scene: entity '" + e.id + "' anim.clip must not be empty");
      if (an.has("loop")) {
        if (!an.at("loop").isBool())
          throw std::runtime_error("scene: entity '" + e.id + "' anim.loop must be a boolean");
        e.animLoop = an.at("loop").boolean(true);
      }
      e.animSpeed = readNum(an, "speed", 1.0f);
      e.animStart = readNum(an, "start", 0.0f);
      if (an.has("fade")) {
        if (!an.at("fade").isNumber())
          throw std::runtime_error("scene: entity '" + e.id + "' anim.fade must be a number");
        e.animFade = an.at("fade").f(0.0f);
      }
      if (!std::isfinite(e.animSpeed))
        throw std::runtime_error("scene: entity '" + e.id + "' anim.speed must be a finite number");
      if (!std::isfinite(e.animStart))
        throw std::runtime_error("scene: entity '" + e.id + "' anim.start must be a finite number");
      if (!std::isfinite(e.animFade) || e.animFade < 0.0f || e.animFade > kAnimFadeMax)
        throw std::runtime_error("scene: entity '" + e.id + "' anim.fade must be in 0.." +
                                 std::to_string(static_cast<int>(kAnimFadeMax)) + " seconds");
      // Sprint 40: optional move clip and speed threshold. Absent moveClip keeps the previous base-clip behavior.
      if (an.has("moveClip")) {
        if (!an.at("moveClip").isString())
          throw std::runtime_error("scene: entity '" + e.id + "' anim.moveClip must be a string");
        e.animMoveClip = an.at("moveClip").string("");
      }
      if (an.has("moveThreshold")) {
        if (!an.at("moveThreshold").isNumber())
          throw std::runtime_error("scene: entity '" + e.id + "' anim.moveThreshold must be a number");
        e.animMoveThreshold = an.at("moveThreshold").f(kAnimMoveThresholdDefault);
        if (!std::isfinite(e.animMoveThreshold) || e.animMoveThreshold < kAnimMoveThresholdMin ||
            e.animMoveThreshold > kAnimMoveThresholdMax)
          throw std::runtime_error("scene: entity '" + e.id + "' anim.moveThreshold must be in 0.." +
                                   std::to_string(static_cast<int>(kAnimMoveThresholdMax)) + " units/s");
      }
    }

    if (ej.has("trigger")) {
      const Json& tr = ej.at("trigger");
      if (!tr.isObject()) throw std::runtime_error("scene: entity '" + e.id + "' trigger must be an object");
      e.trigger = true;
      e.triggerRadius = readNum(tr, "radius", e.triggerRadius);
      if (e.triggerRadius <= 0.0f) throw std::runtime_error("scene: entity '" + e.id + "' trigger radius must be > 0");
    }
    if (ej.has("active")) {
      if (!ej.at("active").isBool()) throw std::runtime_error("scene: entity '" + e.id + "' active must be a boolean");
      e.active = ej.at("active").boolean(true);
    }

    s.entities.push_back(std::move(e));
  }

  if (s.entities.empty()) throw std::runtime_error("scene: 'entities' is empty");
  for (const EntityDef& e : s.entities) {
    if (e.id == "player" && e.collectible)
      throw std::runtime_error("scene: entity 'player' cannot be a collectible (remove its 'collectible' block)");
  }
  return s;
}
