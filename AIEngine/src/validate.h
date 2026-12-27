#pragma once
#include "json.h"
#include "scene.h"

#include <string>
#include <vector>

// Scene validation for the AI loop / CI (Sprint 4): `AIEngine.exe validate [--scene <file>] [--strict] [--report <file>]`.
// Checks entity rules, HUD widget tokens, localization keys, audio clips (WAV format), asset references and
// reachability warnings, then prints / returns a JSON report.
struct ValidationIssue {
  std::string severity;  // "error" | "warning"
  std::string message;
};

struct ValidationResult {
  std::vector<ValidationIssue> issues;
  int errorCount = 0;
  int warningCount = 0;
  int entityCount = 0;
  int collectibleCount = 0;
  int triggerCount = 0;
  int solidCount = 0;
  int dynamicCount = 0;
  int hudWidgetCount = 0;
  int sfxCount = 0;
  int lightCount = 0;

  bool valid() const { return errorCount == 0; }
  Json toJson(const std::string& scenePath, const std::string& sceneName, bool strict) const;
};

// rootDir: project root (the folder containing scenes/, assets/, locales/). Empty = cwd only.
// scenePath: optional path of the scene file being validated (used to resolve flow.nextScene relative to its directory).
ValidationResult validateScene(const SceneDef& scene, const std::string& rootDir,
                               const std::string& scenePath = std::string());
