#pragma once

#include <string>

#include "AppHost.h"
#include "CommandLine.h"
#include "DumpService.h"
#include "Example.h"
#include "ExampleHarness.h"
#include "FrameRunner.h"
#include "VerifyContext.h"

// ---------------------------------------------------------------------------
// examples::Run<E>: entry point of a class-based example.
//
// Lifecycle (see doc/examples-class-based-migration-guide.md 2.2):
//
//   E example; cli.setCollectUnknown(true); example.defineOptions(cli)
//   CommandLine::parse() -> RunOptions; example.configure(options)  // 可改默认值
//   example.cpuOnly() ? -> verify(nullptr, checks) only
//   AppHost host(options, example.camera(), example.deviceRequirement())
//   example.setup(host)                         // one-time Vulkan resources
//   DumpService dumps; FrameRunner runner; runner.run(example)
//   host.waitIdle()
//   example.verify(&host, checks); example.stats(host)
//   Finish -> exit code 0 / 1 / 2 (UsageError) / 77 (SkipError)
// ---------------------------------------------------------------------------

namespace examples {

template <typename E>
int Run(int argc, char **argv, const char *exampleName)
{
    const std::string name = exampleName != nullptr ? exampleName : "example";
    return RunMain(argc, argv, exampleName, [name](CommandLine &cli) -> int {
        // Unknown "--foo [value]" switches are collected into RunOptions::custom
        // so the example's configure() can read its private switches; switches
        // that need multi-value parsing or --help text are registered by
        // defineOptions() before parse().
        cli.setCollectUnknown(true);
        E example;
        example.defineOptions(cli);
        RunOptions options = cli.parse();
        example.configure(options);

        VerifyContext &verify = CurrentVerify();
        if (example.cpuOnly()) {
            example.verify(nullptr, verify);
            return 0;
        }

        AppHost host(options, example.camera(), example.deviceRequirement());
        example.setup(host);

        DumpService dumps(host, options, name, verify);
        FrameRunner runner(host, dumps, options);
        runner.run(example);

        host.waitIdle();
        example.verify(&host, verify);
        example.stats(host);
        return 0;
    });
}

} // namespace examples
