#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace launcher {

using LaunchVariables = std::vector<std::pair<std::string, std::string>>;

// What a game starts with besides the settings the launcher has a control for:
// arguments passed to the converted exe (the game sees them in its argv; AnyPS5 reads
// a few, like --aps5-report=off) and environment variables, mostly AnyPS5's own
// ANYPS5_* options. Settings > While playing holds the ones for every game, Game
// settings each game's own.
struct LaunchOptions {
    std::string arguments;      // as typed: split by SplitArguments
    LaunchVariables variables;  // name, value; in the order they were added

    bool Empty() const { return arguments.empty() && variables.empty(); }
    bool operator==(const LaunchOptions&) const = default;
};

// Splits a line into arguments at spaces and tabs. "..." or '...' keeps spaces
// inside one argument (the quotes go); a quote that isn't closed runs to the end.
// Nothing else is special, so Windows paths keep their backslashes.
std::vector<std::string> SplitArguments(std::string_view line);

// A name a variable can have: letters, digits and _, not starting with a digit.
bool ValidVariableName(std::string_view name);

// The variables the launcher sets itself for the profile's and the game's folders
// (the log file, controls, screenshots, shader cache, add-ons). They can't be changed,
// or the launcher would lose the log and the files it moves for each run.
bool LauncherVariable(std::string_view name);

enum class VariableProblem { None, NoName, BadName, Locked, Twice };

struct VariableCheck {
    VariableProblem problem = VariableProblem::None;
    std::string name;  // the variable it is about
};

// The first variable that can't be used as it is. A row with no name and no value is
// fine (it's dropped on save).
VariableCheck CheckVariables(const LaunchVariables& variables);

// The variables to keep: rows with no name, a bad name or a locked name are dropped,
// and for a name given twice the last one stays, where the first one was.
LaunchVariables UsableVariables(const LaunchVariables& variables);

// The variables as JSON, [{"name": ..., "value": ...}, ...], and back (anything
// unusable is dropped).
nlohmann::json VariablesToJson(const LaunchVariables& variables);
LaunchVariables VariablesFromJson(const nlohmann::json& value);

// The options as one line for a report: VAR=value ... followed by the arguments.
std::string DescribeLaunchOptions(const LaunchOptions& options);

}
