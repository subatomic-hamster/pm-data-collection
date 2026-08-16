#include "cli/cli.h"

#include <cstdio>

#include "cli/commands.h"
#include "pmdata/version.h"

namespace pmdata::cli {
namespace {

struct Command {
  const char* name;
  const char* summary;
  int (*run)(const std::vector<std::string>&);
};

constexpr Command kCommands[] = {
    {"collect", "Collect live market data into a PMDF capture", cmd_collect},
    {"markets", "Resolve and list markets / market families", cmd_markets},
    {"inspect", "Summarise a capture", cmd_inspect},
    {"verify", "Verify capture integrity (nonzero exit on failure)", cmd_verify},
    {"replay", "Deterministically replay a capture", cmd_replay},
    {"export", "Export a capture to JSON/JSONL/CSV/Parquet/XLSX", cmd_export},
    {"search", "Search the local capture index", cmd_search},
    {"doctor", "Check connectivity, clocks, storage and schema", cmd_doctor},
    {"recover", "Detect and finalise incomplete captures", cmd_recover},
    {"version", "Print version information", cmd_version},
};

void print_usage() {
  std::printf("pmdata %s -- Polymarket market data collector\n\n", kCollectorVersion);
  std::printf("Usage: pmdata <command> [options]\n\nCommands:\n");
  for (const auto& c : kCommands) std::printf("  %-9s %s\n", c.name, c.summary);
  std::printf("\nRun 'pmdata <command> --help' for command options.\n");
}

}  // namespace

int run(const std::vector<std::string>& args) {
  if (args.empty() || args[0] == "-h" || args[0] == "--help" || args[0] == "help") {
    print_usage();
    return args.empty() ? 2 : 0;
  }
  if (args[0] == "-V" || args[0] == "--version") {
    return cmd_version({});
  }

  const std::vector<std::string> rest(args.begin() + 1, args.end());
  for (const auto& c : kCommands) {
    if (args[0] == c.name) return c.run(rest);
  }

  std::fprintf(stderr, "pmdata: unknown command '%s'\n", args[0].c_str());
  print_usage();
  return 2;
}

}  // namespace pmdata::cli
