#pragma once
#include <string>
#include <unordered_map>

// Text localization table (Sprint 3). locales/<lang>.json is a flat JSON object: { "key": "text", ... }.
// Missing keys fall back to the scene's inline fallback text (and finally to the key itself).
class Localization {
public:
  // Loads rootDir/locales/<lang>.json (also tries cwd and the executable directory). Returns false when the
  // file is missing or invalid; the previous table is replaced by an empty one in that case.
  bool load(const std::string& lang, const std::string& rootDir);
  std::string tr(const std::string& key, const std::string& fallback = std::string()) const;
  const std::string& lang() const { return lang_; }
  bool loaded() const { return loaded_; }
  size_t size() const { return table_.size(); }

private:
  std::string lang_ = "ja";
  bool loaded_ = false;
  std::unordered_map<std::string, std::string> table_;
};
