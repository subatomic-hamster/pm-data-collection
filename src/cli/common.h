#pragma once

#include <boost/program_options.hpp>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/log.h"

namespace pmdata::cli {

namespace po = boost::program_options;

// Options every command accepts.
po::options_description common_options();

// Applies --quiet/--verbose/--json-logs and loads --config if given.
// Returns false (after printing) when the config file cannot be read.
bool apply_common(const po::variables_map& vm, std::optional<ConfigFile>* config);

// Parses argv for one command. Returns false if help was printed or parsing
// failed; `exit_code` carries the code to return in that case.
bool parse_args(const std::vector<std::string>& args, const po::options_description& description,
                const po::positional_options_description& positional, const char* usage,
                po::variables_map* vm, int* exit_code);

// "12:01:00", "2026-08-15T12:01:00Z", or "+30s" relative to `reference_ns`.
// Bare times of day are resolved against the reference's UTC date.
std::optional<std::int64_t> parse_time_spec(const std::string& text, std::int64_t reference_ns);

std::string default_data_dir(const std::optional<ConfigFile>& config, const po::variables_map& vm);

}  // namespace pmdata::cli
