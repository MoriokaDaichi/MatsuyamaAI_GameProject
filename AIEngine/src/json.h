#pragma once
#include <string>
#include <utility>
#include <vector>

// Minimal text-only JSON DOM used for scenes, configs, reports and logs.
// Keeping the DOM implementation in-tree avoids external dependencies in Phase 0.
class Json {
public:
  enum class Type { Null, Bool, Number, String, Array, Object };

  Type type = Type::Null;
  bool boolValue = false;
  double numberValue = 0.0;
  std::string stringValue;
  std::vector<Json> arrayValue;
  // Ordered key/value pairs so saved scenes, reports and logs keep a stable, human-friendly key order.
  std::vector<std::pair<std::string, Json>> objectValue;

  static Json parse(const std::string& text, const std::string& sourceName = "");
  static Json parseFile(const std::string& path);

  static Json makeObject();
  static Json makeArray();
  static Json makeString(const std::string& v);
  static Json makeNumber(double v);
  static Json makeBool(bool v);

  bool isNull() const { return type == Type::Null; }
  bool isBool() const { return type == Type::Bool; }
  bool isNumber() const { return type == Type::Number; }
  bool isString() const { return type == Type::String; }
  bool isArray() const { return type == Type::Array; }
  bool isObject() const { return type == Type::Object; }

  bool has(const std::string& key) const;
  const Json& at(const std::string& key) const;
  const Json& operator[](size_t index) const;
  size_t size() const;

  // Builder helpers (use only on objects / arrays created with makeObject / makeArray).
  Json& set(const std::string& key, Json value);
  Json& push(Json value);

  double number(double def = 0.0) const { return type == Type::Number ? numberValue : def; }
  float f(float def = 0.0f) const { return type == Type::Number ? (float)numberValue : def; }
  int i(int def = 0) const { return type == Type::Number ? (int)numberValue : def; }
  bool boolean(bool def = false) const { return type == Type::Bool ? boolValue : def; }
  std::string string(const std::string& def = std::string()) const { return type == Type::String ? stringValue : def; }

  // indent >= 0: pretty printed, indent < 0: compact single line.
  std::string dump(int indent = 2) const;

private:
  void dumpTo(std::string& out, int indent, int level) const;
};
