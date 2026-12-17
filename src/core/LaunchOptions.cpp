#include "core/LaunchOptions.hpp"

#include <algorithm>

#include <nlohmann/json.hpp>

namespace launcher {

std::vector<std::string> SplitArguments(std::string_view line) {
    std::vector<std::string> arguments;
    std::string current;
    bool inArgument = false;
    char quote = 0;
    for (const char c : line) {
        if (quote != 0) {
            if (c == quote) quote = 0;
            else current += c;
        } else if (c == '"' || c == '\'') {
            quote = c;
            inArgument = true;  // "" is an empty argument
        } else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (inArgument) arguments.push_back(std::move(current));
            current.clear();
            inArgument = false;
        } else {
            current += c;
            inArgument = true;
        }
    }
    if (inArgument) arguments.push_back(std::move(current));
    return arguments;
}

bool ValidVariableName(std::string_view name) {
    if (name.empty() || (name.front() >= '0' && name.front() <= '9')) return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
}

bool LauncherVariable(std::string_view name) {
    // Windows names are case-insensitive, so ANYPS5_log_file would still replace it there.
    std::string upper(name);
    std::transform(upper.begin(), upper.end(), upper.begin(), [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; });
    for (const char* locked : {"ANYPS5_INPUT_CONFIG", "ANYPS5_SCREENSHOTS", "ANYPS5_LOG_FILE", "ANYPS5_SHADER_CACHE_DIR", "ANYPS5_ENTITLEMENTS"}) {
        if (upper == locked) return true;
    }
    return false;
}

VariableCheck CheckVariables(const LaunchVariables& variables) {
    for (std::size_t i = 0; i < variables.size(); ++i) {
        const auto& [name, value] = variables[i];
        if (name.empty()) {
            if (!value.empty()) return {VariableProblem::NoName, value};
            continue;
        }
        if (!ValidVariableName(name)) return {VariableProblem::BadName, name};
        if (LauncherVariable(name)) return {VariableProblem::Locked, name};
        for (std::size_t j = 0; j < i; ++j) {
            if (variables[j].first == name) return {VariableProblem::Twice, name};
        }
    }
    return {};
}

LaunchVariables UsableVariables(const LaunchVariables& variables) {
    LaunchVariables usable;
    for (const auto& [name, value] : variables) {
        if (!ValidVariableName(name) || LauncherVariable(name)) continue;
        const auto same = std::find_if(usable.begin(), usable.end(), [&](const auto& entry) { return entry.first == name; });
        if (same != usable.end()) same->second = value;
        else usable.emplace_back(name, value);
    }
    return usable;
}

nlohmann::json VariablesToJson(const LaunchVariables& variables) {
    auto list = nlohmann::json::array();
    for (const auto& [name, value] : UsableVariables(variables)) list.push_back({{"name", name}, {"value", value}});
    return list;
}

LaunchVariables VariablesFromJson(const nlohmann::json& value) {
    LaunchVariables variables;
    if (!value.is_array()) return variables;
    for (const auto& entry : value) {
        if (!entry.is_object()) continue;
        const auto name = entry.find("name");
        const auto text = entry.find("value");
        if (name == entry.end() || !name->is_string()) continue;
        variables.emplace_back(name->get<std::string>(), text != entry.end() && text->is_string() ? text->get<std::string>() : std::string());
    }
    return UsableVariables(variables);
}

std::string DescribeLaunchOptions(const LaunchOptions& options) {
    std::string text;
    for (const auto& [name, value] : UsableVariables(options.variables)) text += (text.empty() ? "" : " ") + name + "=" + value;
    for (const auto& argument : SplitArguments(options.arguments)) {
        const bool quote = argument.empty() || argument.find_first_of(" \t") != std::string::npos;
        text += (text.empty() ? "" : " ") + (quote ? "\"" + argument + "\"" : argument);
    }
    return text;
}

}
