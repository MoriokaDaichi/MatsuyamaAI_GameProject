#include "scene.h"

#include "json.h"

#include <stdexcept>

MeshKind meshFromString(const std::string& s) {
  if (s == "sphere") return MeshKind::Sphere;
  if (s == "cube") return MeshKind::Cube;
  if (s == "plane") return MeshKind::Plane;
  if (s == "diamond") return MeshKind::Diamond;
  throw std::runtime_error("scene: unknown mesh '" + s + "' (expected sphere, cube, plane or diamond)");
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

  if (root.has("camera")) {
    const Json& c = root.at("camera");
    if (!c.isObject()) throw std::runtime_error("scene: 'camera' must be an object");
    s.camera.distance = readNum(c, "distance", s.camera.distance);
    s.camera.height = readNum(c, "height", s.camera.height);
    s.camera.lookY = readNum(c, "lookY", s.camera.lookY);
    s.camera.lookZ = readNum(c, "lookZ", s.camera.lookZ);
    s.camera.fovDeg = readNum(c, "fovDeg", s.camera.fovDeg);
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
    s.render.fogDensity = readNum(c, "fogDensity", s.render.fogDensity);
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
    if (!ej.has("mesh")) throw std::runtime_error("scene: entity '" + e.id + "' is missing 'mesh'");
    if (!ej.at("mesh").isString()) throw std::runtime_error("scene: entity '" + e.id + "' has a non-string 'mesh'");
    e.mesh = meshFromString(ej.at("mesh").string(""));

    if (ej.has("transform")) {
      const Json& t = ej.at("transform");
      if (!t.isObject()) throw std::runtime_error("scene: entity '" + e.id + "' transform must be an object");
      e.pos = readVec3(t, "pos", e.pos);
      e.scale = readVec3(t, "scale", e.scale);
    }
    e.color = readVec3(ej, "color", e.color);
    e.emissive = readVec3(ej, "emissive", e.emissive);
    if (ej.has("grid")) e.grid = ej.at("grid").boolean(false);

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

    if (ej.has("motion")) {
      const Json& m = ej.at("motion");
      if (!m.isObject()) throw std::runtime_error("scene: entity '" + e.id + "' motion must be an object");
      e.bobAmp = readNum(m, "bobAmp", 0.0f);
      e.bobFreq = readNum(m, "bobFreq", 0.0f);
      e.spinSpeed = readNum(m, "spin", 0.0f);
    }

    s.entities.push_back(std::move(e));
  }

  if (s.entities.empty()) throw std::runtime_error("scene: 'entities' is empty");
  return s;
}
