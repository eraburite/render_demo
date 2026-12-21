#pragma once

#include <cmath>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

#include "TestReport.h"

// ---------------------------------------------------------------------------
// Assertion collector shared by the examples.
//
// Each check prints one machine-greppable line
//     [verify] <name> ... PASS|FAIL (<detail>)
// and is stored in the report so --json / JUnit can consume the same run.
// Checks are ignored when --verify / --golden was not requested, so examples
// can leave their verification blocks unconditional.
// ---------------------------------------------------------------------------

namespace examples {

namespace detail {

template <typename T>
std::string StringifyValue(const T &value)
{
    std::ostringstream stream;
    if constexpr (std::is_same_v<std::decay_t<T>, bool>) {
        stream << std::boolalpha;
    }
    stream << value;
    return stream.str();
}

} // namespace detail

class VerifyContext {
public:
    void setEnabled(bool enabled) { m_enabled = enabled; }
    bool enabled() const { return m_enabled; }

    void check(const std::string &name, bool condition, const std::string &detail = {});
    void pass(const std::string &name, const std::string &detail = {});
    void fail(const std::string &name, const std::string &detail);

    template <typename Actual, typename Expected>
    void checkEqual(const std::string &name, const Actual &actual, const Expected &expected,
                    const std::string &detail = {})
    {
        if (!m_enabled) {
            return;
        }
        const bool ok = actual == expected;
        std::string info = "actual=" + detail::StringifyValue(actual) + ", expected=" +
                           detail::StringifyValue(expected);
        if (!detail.empty()) {
            info += ", " + detail;
        }
        check(name, ok, info);
    }

    void checkNear(const std::string &name, double actual, double expected, double tolerance,
                   const std::string &detail = {});
    void checkRange(const std::string &name, double actual, double low, double high,
                    const std::string &detail = {});

    int checks() const { return static_cast<int>(m_records.size()); }
    int failures() const;
    int passed() const { return checks() - failures(); }
    const std::vector<TestCheck> &records() const { return m_records; }

    // Prints "[verify] <example>: N checks, M failed" when verification ran.
    void printSummary(const std::string &exampleName) const;

private:
    bool m_enabled = false;
    std::vector<TestCheck> m_records;
};

// The VerifyContext owned by RunMain for the currently executing example.
// Valid only while the example body is running.
VerifyContext &CurrentVerify();

} // namespace examples
