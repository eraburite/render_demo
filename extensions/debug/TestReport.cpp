#include "TestReport.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace {

std::string EscapeJson(const std::string &text)
{
    std::string out;
    out.reserve(text.size() + 8);
    for (const unsigned char ch : text) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20) {
                char buffer[7];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned>(ch));
                out += buffer;
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    return out;
}

std::string EscapeXml(const std::string &text)
{
    std::string out;
    out.reserve(text.size() + 8);
    for (const char ch : text) {
        switch (ch) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default: out.push_back(ch); break;
        }
    }
    return out;
}

void WriteTextFile(const std::filesystem::path &path, const std::string &content)
{
    if (path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            throw std::runtime_error("test report: cannot create directory " + path.parent_path().string() +
                                     ": " + ec.message());
        }
    }
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        throw std::runtime_error("test report: cannot open " + path.string() + " for writing");
    }
    stream << content;
    if (!stream) {
        throw std::runtime_error("test report: failed while writing " + path.string());
    }
}

} // namespace

void WriteJsonReport(const std::filesystem::path &path, const TestReport &report)
{
    std::ostringstream out;
    out << "{\n";
    out << "  \"example\": \"" << EscapeJson(report.example) << "\",\n";
    out << "  \"passed\": " << (report.passed ? "true" : "false") << ",\n";
    out << "  \"exitCode\": " << report.exitCode << ",\n";
    out << "  \"validationErrors\": " << report.validationErrors << ",\n";
    out << "  \"validationWarnings\": " << report.validationWarnings << ",\n";
    out << "  \"note\": \"" << EscapeJson(report.note) << "\",\n";
    out << "  \"checks\": [";
    for (size_t i = 0; i < report.checks.size(); ++i) {
        const TestCheck &check = report.checks[i];
        out << (i == 0 ? "\n" : ",\n");
        out << "    {\"name\": \"" << EscapeJson(check.name) << "\", \"passed\": "
            << (check.passed ? "true" : "false") << ", \"detail\": \"" << EscapeJson(check.detail) << "\"}";
    }
    if (!report.checks.empty()) {
        out << "\n  ";
    }
    out << "]\n}\n";
    WriteTextFile(path, out.str());
}

void WriteJunitReport(const std::filesystem::path &path, const TestReport &report)
{
    uint32_t failures = 0;
    for (const TestCheck &check : report.checks) {
        if (!check.passed) {
            ++failures;
        }
    }
    if (!report.passed && failures == 0) {
        failures = 1;
    }
    const std::string suite = report.example.empty() ? "render_demo" : report.example;
    std::ostringstream out;
    out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out << "<testsuite name=\"" << EscapeXml(suite) << "\" tests=\"" << report.checks.size() << "\" failures=\""
        << failures << "\">\n";
    for (const TestCheck &check : report.checks) {
        out << "  <testcase classname=\"" << EscapeXml(suite) << "\" name=\"" << EscapeXml(check.name) << "\">";
        if (!check.passed) {
            out << "\n    <failure message=\"" << EscapeXml(check.detail) << "\"/>\n  ";
        }
        out << "</testcase>\n";
    }
    if (!report.passed && report.checks.empty()) {
        out << "  <testcase classname=\"" << EscapeXml(suite) << "\" name=\"run\">\n"
            << "    <failure message=\"" << EscapeXml(report.note.empty() ? "failed" : report.note) << "\"/>\n"
            << "  </testcase>\n";
    }
    out << "</testsuite>\n";
    WriteTextFile(path, out.str());
}

void WriteTestReport(const std::filesystem::path &path, const TestReport &report)
{
    const std::string extension = path.extension().string();
    if (extension == ".xml" || extension == ".XML") {
        WriteJunitReport(path, report);
    } else {
        WriteJsonReport(path, report);
    }
}
