#include "localization.h"

#include "json.h"
#include "platform_win32.h"

#include <filesystem>
#include <system_error>

namespace {

std::string findLocaleFile(const std::string& lang, const std::string& rootDir) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path rel = fs::path("locales") / (lang + ".json");
  if (!rootDir.empty()) {
    const fs::path p = fs::path(rootDir) / rel;
    if (fs::exists(p, ec)) return p.string();
  }
  const fs::path cwdp = fs::current_path(ec) / rel;
  if (fs::exists(cwdp, ec)) return cwdp.string();
  const fs::path exep = fs::path(exeDirWide()) / rel;
  if (fs::exists(exep, ec)) return exep.string();
  return std::string();
}

}  // namespace

bool Localization::load(const std::string& lang, const std::string& rootDir) {
  lang_ = lang.empty() ? std::string("ja") : lang;
  table_.clear();
  loaded_ = false;
  const std::string path = findLocaleFile(lang_, rootDir);
  if (path.empty()) return false;
  try {
    const Json root = Json::parseFile(path);
    if (!root.isObject()) return false;
    for (const auto& kv : root.objectValue) {
      if (kv.second.isString()) table_[kv.first] = kv.second.stringValue;
    }
    loaded_ = true;
    return true;
  } catch (...) {
    table_.clear();
    return false;
  }
}

std::string Localization::tr(const std::string& key, const std::string& fallback) const {
  const auto it = table_.find(key);
  if (it != table_.end()) return it->second;
  if (!fallback.empty()) return fallback;
  return key;
}
