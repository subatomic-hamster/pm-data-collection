#include <cstdio>

#include "cli/commands.h"
#include "cli/common.h"
#include "exporter/exporter.h"
#include "replay/replay.h"

namespace pmdata::cli {

int cmd_export(const Args& args) {
  po::options_description options("export options");
  options.add_options()
      ("path", po::value<std::string>(), "capture directory or .pmdf file")
      ("format,f", po::value<std::string>()->default_value("json"),
       "json, jsonl, csv, parquet or xlsx")
      ("view", po::value<std::vector<std::string>>()->composing(),
       "events, trades, bbo, book, snapshots, candles, analytics, gaps, raw (repeatable)")
      ("output,o", po::value<std::string>(), "output file, or basename when several views")
      ("interval", po::value<std::string>()->default_value("1m"), "candle/analytics interval")
      ("depth", po::value<std::size_t>()->default_value(0), "book levels per side (0 = all)")
      ("from", po::value<std::string>(), "start time (HH:MM:SS, ISO-8601 or +duration)")
      ("to", po::value<std::string>(), "end time")
      ("from-sequence", po::value<std::uint64_t>(), "start capture sequence")
      ("to-sequence", po::value<std::uint64_t>(), "end capture sequence")
      ("overwrite", po::bool_switch(), "replace existing output files");
  options.add(common_options());

  po::positional_options_description positional;
  positional.add("path", 1);

  po::variables_map vm;
  int exit_code = 0;
  if (!parse_args(args, options, positional,
                  "Usage: pmdata export <capture> --format parquet [--view trades]", &vm,
                  &exit_code)) {
    return exit_code;
  }
  std::optional<ConfigFile> config;
  if (!apply_common(vm, &config)) return 2;
  if (vm.count("path") == 0) {
    std::fprintf(stderr, "pmdata: export needs a capture path\n");
    return 2;
  }

  exporter::ExportRequest request;
  request.input = vm["path"].as<std::string>();
  request.overwrite = vm["overwrite"].as<bool>();

  const auto format = exporter::format_from_string(vm["format"].as<std::string>());
  if (!format) {
    std::fprintf(stderr, "pmdata: unknown --format '%s'\n", vm["format"].as<std::string>().c_str());
    return 2;
  }
  request.format = *format;

  request.views.clear();
  if (vm.count("view") != 0) {
    for (const auto& name : vm["view"].as<std::vector<std::string>>()) {
      const auto view = exporter::view_from_string(name);
      if (!view) {
        std::fprintf(stderr, "pmdata: unknown --view '%s'\n", name.c_str());
        return 2;
      }
      request.views.push_back(*view);
    }
  } else {
    request.views.push_back(exporter::View::kEvents);
  }

  if (!parse_duration(vm["interval"].as<std::string>(), &request.options.candle_interval_ns)) {
    std::fprintf(stderr, "pmdata: invalid --interval\n");
    return 2;
  }
  request.options.book_depth = vm["depth"].as<std::size_t>();
  if (vm.count("from-sequence") != 0) {
    request.options.from_sequence = vm["from-sequence"].as<std::uint64_t>();
  }
  if (vm.count("to-sequence") != 0) {
    request.options.to_sequence = vm["to-sequence"].as<std::uint64_t>();
  }
  if (vm.count("output") != 0) request.output = vm["output"].as<std::string>();

  if (vm.count("from") != 0 || vm.count("to") != 0) {
    std::string error;
    auto probe = replay::ReplayFeed::open(
        request.input, replay::Options{0.0, kNoTimestamp, kNoTimestamp, 0, 0, false}, &error);
    if (!probe) {
      std::fprintf(stderr, "pmdata: %s\n", error.c_str());
      return 1;
    }
    const std::int64_t reference = probe->stats().first_ns;
    if (vm.count("from") != 0) {
      const auto value = parse_time_spec(vm["from"].as<std::string>(), reference);
      if (!value) {
        std::fprintf(stderr, "pmdata: invalid --from\n");
        return 2;
      }
      request.options.from_ns = *value;
    }
    if (vm.count("to") != 0) {
      const auto value = parse_time_spec(vm["to"].as<std::string>(), reference);
      if (!value) {
        std::fprintf(stderr, "pmdata: invalid --to\n");
        return 2;
      }
      request.options.to_ns = *value;
    }
  }

  std::vector<std::filesystem::path> written;
  std::string error;
  if (!exporter::run_export(request, &written, &error)) {
    std::fprintf(stderr, "pmdata: export failed: %s\n", error.c_str());
    return 1;
  }

  for (const auto& path : written) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    std::printf("wrote %s (%llu bytes)\n", path.c_str(),
                static_cast<unsigned long long>(ec ? 0 : size));
  }
  return 0;
}

}  // namespace pmdata::cli
