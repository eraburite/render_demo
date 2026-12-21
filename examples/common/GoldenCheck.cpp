#include "GoldenCheck.h"

#include <iomanip>
#include <sstream>
#include <system_error>
#include <utility>

#include "CommandLine.h"
#include "ImageCompare.h"
#include "VerifyContext.h"

namespace examples {

GoldenCheck::GoldenCheck(const RunOptions &options, std::string exampleName) :
    m_active(options.golden),
    m_update(options.updateGolden),
    m_tolerance(static_cast<uint8_t>(options.tolerance)),
    m_root(options.golden ? options.goldenDir / exampleName : std::filesystem::path{}),
    m_stagingDir(options.dumpDir / "golden" / exampleName)
{
}

std::filesystem::path GoldenCheck::baselinePath(const std::string &label) const
{
    return m_root / (label + ".ppm");
}

void GoldenCheck::evaluate(const std::string &label, const std::filesystem::path &capturedPpm,
                           VerifyContext &verify) const
{
    if (!m_active) {
        return;
    }
    const std::filesystem::path baseline = baselinePath(label);
    std::error_code ec;

    if (m_update) {
        std::filesystem::create_directories(baseline.parent_path(), ec);
        if (!ec) {
            std::filesystem::copy_file(capturedPpm, baseline, std::filesystem::copy_options::overwrite_existing, ec);
        }
        const bool ok = !ec;
        verify.check("golden " + label + " updated", ok, ok ? baseline.string() : ec.message());
        if (ok) {
            std::error_code removeEc;
            std::filesystem::remove(capturedPpm, removeEc);
        }
        return;
    }

    if (!std::filesystem::exists(baseline)) {
        verify.check("golden " + label, false,
                     "missing baseline " + baseline.string() + " (run with --update-golden)");
        return;
    }

    ImageCompareOptions compareOptions;
    compareOptions.channelTolerance = m_tolerance;
    const ImageCompareResult result = ComparePpmFiles(baseline, capturedPpm, compareOptions);
    const bool ok = result.ok && result.mismatchedPixels == 0;

    std::ostringstream detail;
    detail << "mismatched=" << result.mismatchedPixels << "/" << result.comparedPixels
           << " maxAbs=" << result.maxAbsDiff << " meanAbs=" << std::fixed << std::setprecision(3)
           << result.meanAbsDiff << " rms=" << result.rmsDiff << " tolerance=" << static_cast<unsigned>(m_tolerance)
           << " baseline=" << baseline.string();
    if (!result.ok && !result.error.empty()) {
        detail << " error=" << result.error;
    }
    if (ok) {
        std::error_code removeEc;
        std::filesystem::remove(capturedPpm, removeEc);
    } else {
        detail << " captured=" << capturedPpm.string();
    }
    verify.check("golden " + label, ok, detail.str());
}

} // namespace examples
