#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

// ---------------------------------------------------------------------------
// L4 golden-image helper (design doc 4.6 / P3).
//
// Golden files live under <goldenDir>/<example>/<label>.ppm, one P6 PPM per
// captured image.  Examples still capture through ImageDump::DumpImages (so
// the file on disk and the on-screen Debug View share one encoding); this
// helper only decides where the capture goes and how it is judged:
//
//   --golden DIR                 compare every label against its baseline
//   --golden DIR --update-golden install the capture as the new baseline
//   --golden DIR --tolerance T   allow per-channel differences <= T
//
// A missing baseline is a failure that points at --update-golden, never a
// silent pass.
// ---------------------------------------------------------------------------

namespace examples {

struct RunOptions;
class VerifyContext;

class GoldenCheck {
public:
    GoldenCheck(const RunOptions &options, std::string exampleName);

    bool active() const { return m_active; }
    bool update() const { return m_update; }
    uint8_t tolerance() const { return m_tolerance; }
    const std::filesystem::path &root() const { return m_root; }

    // Where DumpImages should write the captured frame(s) before evaluation.
    // Lives under the (ignored) dump directory and is cleaned up after use.
    const std::filesystem::path &stagingDir() const { return m_stagingDir; }

    std::filesystem::path baselinePath(const std::string &label) const;

    // Evaluates one captured PPM: installs it with --update-golden, otherwise
    // compares it with ImageCompare::ComparePpmFiles and records one
    // [verify] golden <label> check.
    void evaluate(const std::string &label, const std::filesystem::path &capturedPpm,
                  VerifyContext &verify) const;

private:
    bool m_active = false;
    bool m_update = false;
    uint8_t m_tolerance = 0;
    std::filesystem::path m_root;
    std::filesystem::path m_stagingDir;
};

} // namespace examples
