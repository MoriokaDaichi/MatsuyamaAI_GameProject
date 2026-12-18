#pragma once
#include "game.h"

#include <string>

// Save-game text JSON (Sprint 3): { "version": 1, "scene": "<scene name>", "savedAt": "...", "state": { ...Game state... } }.
// AI / humans can read and diff saves. Writing creates parent directories.

bool writeSaveFile(const std::string& path, const Game& game);
// Returns false and fills errOut on missing/invalid file or scene mismatch; game is left untouched on failure.
bool readSaveFile(const std::string& path, Game& game, std::string& errOut);
