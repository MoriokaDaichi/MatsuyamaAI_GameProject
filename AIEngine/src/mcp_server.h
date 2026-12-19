#pragma once

// Minimal Model Context Protocol server (Sprint 4) for AI assistants: `AIEngine.exe mcp`.
// Speaks newline-delimited JSON-RPC 2.0 over stdin/stdout (stdout is reserved for protocol messages; diagnostics
// must not be printed there). Exposes tools: validate_scene, run_playtest, capture_screenshot, image_diff, read_scene.
int runMcpServer();
