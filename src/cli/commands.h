#pragma once

#include <string>
#include <vector>

namespace pmdata::cli {

using Args = std::vector<std::string>;

int cmd_collect(const Args& args);
int cmd_markets(const Args& args);
int cmd_inspect(const Args& args);
int cmd_verify(const Args& args);
int cmd_replay(const Args& args);
int cmd_export(const Args& args);
int cmd_search(const Args& args);
int cmd_doctor(const Args& args);
int cmd_recover(const Args& args);
int cmd_version(const Args& args);

}  // namespace pmdata::cli
