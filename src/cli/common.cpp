#include "cli/common.h"

#include <time.h>

#include <cstdio>
#include <iostream>

#include "core/clock.h"

namespace pmdata::cli {

po::options_description common_options() {
  po::options_description options("Common options");
  options.add_options()
      ("help,h", "show this help")
      ("config", po::value<std::string>(), "YAML configuration file (CLI options win)")
      ("quiet", po::bool_switch(), "errors only")
      ("verbose,v", po::bool_switch(), "debug logging")
      ("json-logs", po::bool_switch(), "structured JSON logs on stderr");
  return options;
}

bool apply_common(const po::variables_map& vm, std::optional<ConfigFile>* config) {
  LogOptions log;
  if (vm.count("quiet") != 0 && vm["quiet"].as<bool>()) log.level = LogLevel::kError;
  if (vm.count("verbose") != 0 && vm["verbose"].as<bool>()) log.level = LogLevel::kDebug;
  if (vm.count("json-logs") != 0 && vm["json-logs"].as<bool>()) log.json = true;
  log_init(log);

  if (vm.count("config") != 0) {
    std::string error;
    auto loaded = ConfigFile::load(vm["config"].as<std::string>(), &error);
    if (!loaded) {
      std::fprintf(stderr, "pmdata: %s\n", error.c_str());
      return false;
    }
    *config = std::move(loaded);
  }
  return true;
}

bool parse_args(const std::vector<std::string>& args, const po::options_description& description,
                const po::positional_options_description& positional, const char* usage,
                po::variables_map* vm, int* exit_code) {
  try {
    po::store(po::command_line_parser(args).options(description).positional(positional).run(), *vm);
    po::notify(*vm);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "pmdata: %s\n", e.what());
    *exit_code = 2;
    return false;
  }

  if (vm->count("help") != 0) {
    std::printf("%s\n\n", usage);
    std::cout << description << std::endl;
    *exit_code = 0;
    return false;
  }
  return true;
}

std::optional<std::int64_t> parse_time_spec(const std::string& text, std::int64_t reference_ns) {
  if (text.empty()) return std::nullopt;

  if (text[0] == '+' || text[0] == '-') {
    std::int64_t delta = 0;
    if (!parse_duration(std::string_view(text).substr(1), &delta)) return std::nullopt;
    if (reference_ns == kNoTimestamp) return std::nullopt;
    return text[0] == '+' ? reference_ns + delta : reference_ns - delta;
  }

  if (text.find('T') != std::string::npos || text.find('-') != std::string::npos) {
    const auto parsed = parse_iso8601(text);
    if (parsed.present()) return parsed.ns;
    return std::nullopt;
  }

  int h = 0, m = 0, s = 0;
  const int fields = std::sscanf(text.c_str(), "%d:%d:%d", &h, &m, &s);
  if (fields < 2) return std::nullopt;
  if (reference_ns == kNoTimestamp) return std::nullopt;

  const std::time_t reference_seconds = static_cast<std::time_t>(reference_ns / 1'000'000'000LL);
  ::tm tm{};
  ::gmtime_r(&reference_seconds, &tm);
  tm.tm_hour = h;
  tm.tm_min = m;
  tm.tm_sec = s;
  return static_cast<std::int64_t>(::timegm(&tm)) * 1'000'000'000LL;
}

std::string default_data_dir(const std::optional<ConfigFile>& config, const po::variables_map& vm) {
  if (vm.count("output") != 0) return vm["output"].as<std::string>();
  if (vm.count("data-dir") != 0) return vm["data-dir"].as<std::string>();
  if (config) {
    if (auto value = config->get_string("collector.output_directory")) return *value;
    if (auto value = config->get_string("storage.output_directory")) return *value;
  }
  return "./data";
}

}  // namespace pmdata::cli
