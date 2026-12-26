#include "CommandLine.h"

#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <sstream>

namespace examples {

uint32_t ParseU32(const std::string &flag, const std::string &text, uint32_t minValue, uint32_t maxValue)
{
    uint64_t value = 0;
    const char *begin = text.data();
    const char *end = text.data() + text.size();
    const auto result = std::from_chars(begin, end, value);
    if (text.empty() || result.ec != std::errc{} || result.ptr != end || value > maxValue) {
        std::ostringstream message;
        message << flag << " expects an integer";
        if (minValue != 0 || maxValue != std::numeric_limits<uint32_t>::max()) {
            message << " in [" << minValue << ", " << maxValue << "]";
        }
        message << ", got '" << text << "'";
        throw std::runtime_error(message.str());
    }
    if (value < minValue) {
        std::ostringstream message;
        message << flag << " expects a value >= " << minValue << ", got '" << text << "'";
        throw std::runtime_error(message.str());
    }
    return static_cast<uint32_t>(value);
}

int32_t ParseI32(const std::string &flag, const std::string &text)
{
    int32_t value = 0;
    const char *begin = text.data();
    const char *end = text.data() + text.size();
    const auto result = std::from_chars(begin, end, value);
    if (text.empty() || result.ec != std::errc{} || result.ptr != end) {
        throw std::runtime_error(flag + " expects an integer, got '" + text + "'");
    }
    return value;
}

double ParseDouble(const std::string &flag, const std::string &text, double minValue, double maxValue)
{
    if (text.empty()) {
        throw std::runtime_error(flag + " expects a number, got ''");
    }
    errno = 0;
    char *end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (errno != 0 || end == text.c_str() || *end != '\0' || !std::isfinite(value)) {
        throw std::runtime_error(flag + " expects a number, got '" + text + "'");
    }
    if (value < minValue || value > maxValue) {
        std::ostringstream message;
        message << flag << " expects a value in [" << minValue << ", " << maxValue << "], got '" << text << "'";
        throw std::runtime_error(message.str());
    }
    return value;
}

float ParseFloat(const std::string &flag, const std::string &text, float minValue, float maxValue)
{
    const double value = ParseDouble(flag, text, static_cast<double>(minValue), static_cast<double>(maxValue));
    return static_cast<float>(value);
}

namespace {

const std::vector<std::string> &SharedNames()
{
    static const std::vector<std::string> names = {
        "--frames", "--width", "--height", "--hidden", "--fixed-dt", "--seed",
        "--resize-after", "--resize", "--dump", "--dump-after", "--dump-dir",
        "--capture", "--view", "--verify", "--stats", "--golden", "--tolerance",
        "--update-golden", "--strict-validation", "--no-strict-validation",
        "--json", "--help", "-h",
    };
    return names;
}

} // namespace

CommandLine::CommandLine(int argc, char **argv, std::string programName) :
    m_argc(argc),
    m_argv(argv),
    m_programName(std::move(programName))
{
}

bool CommandLine::IsSharedName(const std::string &name) const
{
    for (const std::string &shared : SharedNames()) {
        if (shared == name) {
            return true;
        }
    }
    return false;
}

CommandLine &CommandLine::onFlag(const std::string &name, FlagHandler handler, const std::string &help)
{
    if (IsSharedName(name)) {
        throw std::logic_error(m_programName + ": '" + name + "' is a shared flag");
    }
    if (m_custom.count(name) != 0) {
        throw std::logic_error(m_programName + ": duplicate option registration for '" + name + "'");
    }
    CustomSwitch entry;
    entry.takesValue = false;
    entry.help = help;
    entry.flagHandler = std::move(handler);
    m_custom.emplace(name, std::move(entry));
    return *this;
}

CommandLine &CommandLine::onOption(const std::string &name, ValueHandler handler, const std::string &help,
                                   const std::string &valueName)
{
    if (IsSharedName(name)) {
        throw std::logic_error(m_programName + ": '" + name + "' is a shared option");
    }
    if (m_custom.count(name) != 0) {
        throw std::logic_error(m_programName + ": duplicate option registration for '" + name + "'");
    }
    CustomSwitch entry;
    entry.takesValue = true;
    entry.valueName = valueName;
    entry.help = help;
    entry.valueHandler = [handler = std::move(handler)](const std::vector<std::string> &values) {
        handler(values.at(0));
    };
    m_custom.emplace(name, std::move(entry));
    return *this;
}

CommandLine &CommandLine::onValues(const std::string &name, size_t count,
                                   std::function<void(const std::vector<std::string> &)> handler,
                                   const std::string &help, const std::string &valueNames)
{
    if (IsSharedName(name)) {
        throw std::logic_error(m_programName + ": '" + name + "' is a shared option");
    }
    if (m_custom.count(name) != 0) {
        throw std::logic_error(m_programName + ": duplicate option registration for '" + name + "'");
    }
    if (count == 0) {
        throw std::logic_error(m_programName + ": '" + name + "' must take at least one value");
    }
    CustomSwitch entry;
    entry.takesValue = true;
    entry.valueCount = count;
    entry.valueName = valueNames;
    entry.help = help;
    entry.valueHandler = std::move(handler);
    m_custom.emplace(name, std::move(entry));
    return *this;
}

void CommandLine::printSharedUsage() const
{
    std::cout << "通用选项:\n"
              << "  --frames N                     有界运行帧数（与 --dump/--capture 取最严）\n"
              << "  --width N --height N           窗口/交换链尺寸（默认 800x600）\n"
              << "  --hidden                       隐藏窗口（仍需 surface）\n"
              << "  --fixed-dt S                   固定时间步（确定性时钟）\n"
              << "  --seed N                       随机种子（默认 0）\n"
              << "  --resize-after N --resize WxH  脚本化 resize（在渲染 N 帧后触发）\n"
              << "  --dump [--dump-after N] [--dump-dir D]  抓取指定帧并退出\n"
              << "  --capture N [--view I]         运行 N 帧后抓取并退出（DebugCaptureOptions）\n"
              << "  --verify                       运行断言，失败返回 1\n"
              << "  --stats                        打印 [stats] k=v\n"
              << "  --golden DIR [--tolerance T] [--update-golden]  金图比较/更新\n"
              << "  --strict-validation            有 validation error 即失败（测试模式默认开）\n"
              << "  --no-strict-validation         关闭严格 validation 检查\n"
              << "  --json PATH                    输出 JSON 报告（.xml 输出 JUnit）\n"
              << "  --help, -h                     显示帮助\n";
}

void CommandLine::printUsage() const
{
    std::cout << "usage: " << m_programName << " [options]\n";
    if (!m_description.empty()) {
        std::cout << "\n" << m_description << "\n";
    }
    std::cout << "\n";
    printSharedUsage();
    if (!m_custom.empty()) {
        std::cout << "\n示例选项:\n";
        for (const auto &[name, entry] : m_custom) {
            std::cout << "  " << name;
            if (entry.takesValue) {
                std::cout << " " << entry.valueName;
            }
            if (!entry.help.empty()) {
                std::cout << "    " << entry.help;
            }
            std::cout << "\n";
        }
    }
}

const RunOptions &CommandLine::parse()
{
    if (m_parsed) {
        return m_options;
    }

    for (int i = 1; i < m_argc; ++i) {
        const std::string raw = m_argv[i];
        std::string name = raw;
        std::string inlineValue;
        bool hasInline = false;
        if (raw.size() > 2 && raw[0] == '-' && raw[1] == '-') {
            const size_t equals = raw.find('=');
            if (equals != std::string::npos) {
                name = raw.substr(0, equals);
                inlineValue = raw.substr(equals + 1);
                hasInline = true;
            }
        }

        if (name == "--help" || name == "-h") {
            if (hasInline) {
                throw CommandLineError(m_programName + ": " + name + " does not take a value");
            }
            printUsage();
            throw HelpRequested{};
        }

        const auto takeValue = [&](const std::string &optionName) -> std::string {
            if (hasInline) {
                return inlineValue;
            }
            if (i + 1 >= m_argc) {
                throw CommandLineError(m_programName + ": " + optionName + " needs a value");
            }
            return m_argv[++i];
        };
        const auto rejectValue = [&](const std::string &optionName) {
            if (hasInline) {
                throw CommandLineError(m_programName + ": " + optionName + " does not take a value");
            }
        };
        const auto withContext = [&](const std::string &optionName, const auto &handler) {
            try {
                handler();
            } catch (const std::exception &error) {
                throw CommandLineError(m_programName + ": " + optionName + ": " + error.what());
            }
        };

        if (name == "--frames") {
            const std::string value = takeValue(name);
            withContext(name, [&]() { m_options.frames = ParseU32(name, value); });
        } else if (name == "--width") {
            const std::string value = takeValue(name);
            withContext(name, [&]() {
                m_options.width = ParseU32(name, value, 1);
                m_options.widthSet = true;
            });
        } else if (name == "--height") {
            const std::string value = takeValue(name);
            withContext(name, [&]() {
                m_options.height = ParseU32(name, value, 1);
                m_options.heightSet = true;
            });
        } else if (name == "--hidden") {
            rejectValue(name);
            m_options.hidden = true;
        } else if (name == "--fixed-dt") {
            const std::string value = takeValue(name);
            withContext(name, [&]() {
                m_options.fixedDt = ParseFloat(name, value, 1.0e-6f);
                m_options.fixedDtSet = true;
            });
        } else if (name == "--seed") {
            const std::string value = takeValue(name);
            withContext(name, [&]() {
                m_options.seed = ParseU32(name, value);
                m_options.seedSet = true;
            });
        } else if (name == "--resize-after") {
            const std::string value = takeValue(name);
            withContext(name, [&]() {
                m_options.resizeAfter = ParseU32(name, value, 1);
                m_options.resizeAfterSet = true;
            });
        } else if (name == "--resize") {
            const std::string value = takeValue(name);
            withContext(name, [&]() {
                const size_t separator = value.find_first_of("xX");
                if (separator == std::string::npos) {
                    throw std::runtime_error("expects WxH, got '" + value + "'");
                }
                m_options.resizeWidth = ParseU32("--resize width", value.substr(0, separator), 1);
                m_options.resizeHeight = ParseU32("--resize height", value.substr(separator + 1), 1);
                m_options.resizeSet = true;
            });
        } else if (name == "--dump") {
            rejectValue(name);
            m_options.dump = true;
        } else if (name == "--dump-after") {
            const std::string value = takeValue(name);
            withContext(name, [&]() {
                m_options.dumpAfter = ParseU32(name, value, 1, 100000);
                m_options.dumpAfterSet = true;
                if (!m_options.dump) {
                    m_options.dump = true;
                }
            });
        } else if (name == "--dump-dir") {
            const std::string value = takeValue(name);
            if (value.empty()) {
                throw CommandLineError(m_programName + ": --dump-dir needs a non-empty value");
            }
            m_options.dumpDir = value;
        } else if (name == "--capture") {
            const std::string value = takeValue(name);
            withContext(name, [&]() {
                m_options.captureAfter = ParseU32(name, value, 1, 600);
                m_options.capture = true;
            });
        } else if (name == "--view") {
            const std::string value = takeValue(name);
            withContext(name, [&]() {
                m_options.view = ParseU32(name, value, 0, 9);
                m_options.viewSpecified = true;
            });
        } else if (name == "--verify") {
            rejectValue(name);
            m_options.verify = true;
        } else if (name == "--stats") {
            rejectValue(name);
            m_options.stats = true;
        } else if (name == "--golden") {
            const std::string value = takeValue(name);
            if (value.empty()) {
                throw CommandLineError(m_programName + ": --golden needs a directory");
            }
            m_options.goldenDir = value;
            m_options.golden = true;
        } else if (name == "--tolerance") {
            const std::string value = takeValue(name);
            withContext(name, [&]() {
                m_options.tolerance = ParseDouble(name, value, 0.0, 255.0);
                m_options.toleranceSet = true;
            });
        } else if (name == "--update-golden") {
            rejectValue(name);
            m_options.updateGolden = true;
        } else if (name == "--strict-validation") {
            rejectValue(name);
            m_options.strictValidation = true;
            m_options.strictValidationSet = true;
        } else if (name == "--no-strict-validation") {
            rejectValue(name);
            m_options.strictValidation = false;
            m_options.strictValidationSet = true;
        } else if (name == "--json") {
            const std::string value = takeValue(name);
            if (value.empty()) {
                throw CommandLineError(m_programName + ": --json needs a path");
            }
            m_options.jsonPath = value;
            m_options.json = true;
        } else {
            const auto custom = m_custom.find(name);
            if (custom == m_custom.end()) {
                if (!m_collectUnknown) {
                    throw CommandLineError(m_programName + ": unknown argument " + raw);
                }
                if (hasInline) {
                    m_options.custom[name] = inlineValue;
                } else if (i + 1 < m_argc && m_argv[i + 1] != nullptr &&
                           std::string(m_argv[i + 1]).rfind("--", 0) != 0) {
                    m_options.custom[name] = m_argv[++i];
                } else {
                    m_options.custom[name] = "1";
                }
                continue;
            }
            const CustomSwitch &entry = custom->second;
            if (!entry.takesValue) {
                rejectValue(name);
                if (entry.flagHandler) {
                    entry.flagHandler();
                }
            } else {
                std::vector<std::string> values;
                values.reserve(entry.valueCount);
                if (hasInline) {
                    values.push_back(inlineValue);
                }
                while (values.size() < entry.valueCount) {
                    if (i + 1 >= m_argc) {
                        throw CommandLineError(m_programName + ": " + name + " needs " +
                                               std::to_string(entry.valueCount) + " value(s)");
                    }
                    values.push_back(m_argv[++i]);
                }
                if (entry.valueHandler) {
                    try {
                        entry.valueHandler(values);
                    } catch (const std::exception &error) {
                        throw CommandLineError(m_programName + ": " + name + ": " + error.what());
                    }
                }
            }
        }
    }

    if (m_options.resizeAfterSet && !m_options.resizeSet) {
        throw CommandLineError(m_programName + ": --resize-after needs --resize WxH");
    }
    if (m_options.resizeSet && !m_options.resizeAfterSet) {
        throw CommandLineError(m_programName + ": --resize WxH needs --resize-after N");
    }
    if (m_options.updateGolden && !m_options.golden) {
        throw CommandLineError(m_programName + ": --update-golden needs --golden DIR");
    }
    m_parsed = true;
    return m_options;
}

std::string RunOptions::getString(const std::string &name, const std::string &fallback) const
{
    const auto it = custom.find(name);
    return it == custom.end() ? fallback : it->second;
}

uint32_t RunOptions::getU32(const std::string &name, uint32_t fallback) const
{
    const auto it = custom.find(name);
    if (it == custom.end()) {
        return fallback;
    }
    try {
        return ParseU32(name, it->second);
    } catch (const std::exception &error) {
        throw UsageError(error.what());
    }
}

int32_t RunOptions::getI32(const std::string &name, int32_t fallback) const
{
    const auto it = custom.find(name);
    if (it == custom.end()) {
        return fallback;
    }
    try {
        return ParseI32(name, it->second);
    } catch (const std::exception &error) {
        throw UsageError(error.what());
    }
}

float RunOptions::getFloat(const std::string &name, float fallback) const
{
    const auto it = custom.find(name);
    if (it == custom.end()) {
        return fallback;
    }
    try {
        return ParseFloat(name, it->second);
    } catch (const std::exception &error) {
        throw UsageError(error.what());
    }
}

} // namespace examples
