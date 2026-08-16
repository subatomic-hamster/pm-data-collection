#pragma once

#include <string>
#include <vector>

namespace pmdata::cli {

// argv[1..] -> process exit code. Nonzero means the command failed; `verify`
// in particular uses this to signal an invalid capture.
int run(const std::vector<std::string>& args);

}  // namespace pmdata::cli
