#include "VerifyContext.h"

#include <cmath>
#include <iomanip>
#include <iostream>

namespace examples {

void VerifyContext::check(const std::string &name, bool condition, const std::string &detail)
{
    if (!m_enabled) {
        return;
    }
    TestCheck record;
    record.name = name;
    record.passed = condition;
    record.detail = detail;
    m_records.push_back(record);

    std::cout << "[verify] " << name << " ... " << (condition ? "PASS" : "FAIL");
    if (!detail.empty()) {
        std::cout << " (" << detail << ")";
    }
    std::cout << "\n";
}

void VerifyContext::pass(const std::string &name, const std::string &detail)
{
    check(name, true, detail);
}

void VerifyContext::fail(const std::string &name, const std::string &detail)
{
    check(name, false, detail);
}

void VerifyContext::checkNear(const std::string &name, double actual, double expected, double tolerance,
                              const std::string &detail)
{
    if (!m_enabled) {
        return;
    }
    const bool ok = std::isfinite(actual) && std::isfinite(expected) && std::fabs(actual - expected) <= tolerance;
    std::ostringstream stream;
    stream << std::setprecision(6) << "actual=" << actual << ", expected=" << expected << ", tol=" << tolerance;
    if (!detail.empty()) {
        stream << ", " << detail;
    }
    check(name, ok, stream.str());
}

void VerifyContext::checkRange(const std::string &name, double actual, double low, double high,
                               const std::string &detail)
{
    if (!m_enabled) {
        return;
    }
    const bool ok = std::isfinite(actual) && actual >= low && actual <= high;
    std::ostringstream stream;
    stream << std::setprecision(6) << "actual=" << actual << ", range=[" << low << ", " << high << "]";
    if (!detail.empty()) {
        stream << ", " << detail;
    }
    check(name, ok, stream.str());
}

int VerifyContext::failures() const
{
    int failed = 0;
    for (const TestCheck &record : m_records) {
        if (!record.passed) {
            ++failed;
        }
    }
    return failed;
}

void VerifyContext::printSummary(const std::string &exampleName) const
{
    if (!m_enabled) {
        return;
    }
    std::cout << "[verify] " << exampleName << ": " << checks() << " checks, " << failures() << " failed\n";
}

} // namespace examples
