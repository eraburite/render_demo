#pragma once

#include <functional>

#include "CapabilityGate.h"
#include "CommandLine.h"
#include "VerifyContext.h"

// ---------------------------------------------------------------------------
// Unified example entry point (DESIGN.md test framework P0).
//
// Replaces the ~10-line try/catch main() repeated in every example:
//   * parses shared switches through CommandLine (new-style examples)
//     or forwards legacy arguments after stripping harness-only switches;
//   * maps exceptions to stderr + exit code 1, SkipError to exit code 77;
//   * turns on strict validation checking in test mode;
//   * prints the [verify] summary and writes --json / JUnit reports.
// ---------------------------------------------------------------------------

namespace examples {

// New style: body registers custom switches with cli.onFlag()/onOption(),
// calls const RunOptions &run = cli.parse(), then runs the example.
using ExampleMain = std::function<int(CommandLine &)>;

// Legacy style: example still parses its own arguments (minus harness-only
// switches such as --strict-validation / --json, which RunMain strips).
using LegacyExampleMain = std::function<void(int, char **)>;

int RunMain(int argc, char **argv, const char *exampleName, ExampleMain body);
int RunMain(int argc, char **argv, const char *exampleName, LegacyExampleMain body);

} // namespace examples
