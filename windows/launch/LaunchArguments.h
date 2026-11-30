#pragma once

#include <string_view>
#include <vector>

namespace preview_launch {
constexpr std::wstring_view newWindowFlag = L"--new-window";
constexpr wchar_t cliNewWindowEnv[] = L"FLASHPEEK_CLI_NEW_WINDOW";

struct Arguments {
    std::vector<std::wstring_view> values;
    bool newWindow{};
};

// Leave --path/--lang operands and the literal path after -- to the CLI parser.
inline bool parseArguments(int count, wchar_t** argv, Arguments& out) {
    bool operand = false, literal = false, utility = false;
    for (int i = 1; i < count; ++i) {
        const std::wstring_view arg = argv[i];
        if (!operand && !literal && arg == newWindowFlag) {
            if (out.newWindow) return false;
            out.newWindow = true;
            continue;
        }
        if (!operand && !literal) {
            if (arg == L"--") literal = true;
            operand = arg == L"--path" || arg == L"--lang";
            if (arg == L"-h" || arg == L"--help" || arg == L"-v" || arg == L"--version" ||
                arg == L"--close" || arg == L"--neighbors") utility = true;
        } else operand = false;
        out.values.push_back(arg);
    }
    return !out.newWindow || (!out.values.empty() && !utility);
}
}
