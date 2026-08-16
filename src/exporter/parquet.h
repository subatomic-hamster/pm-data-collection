#pragma once

#include <filesystem>
#include <string>

#include "exporter/table.h"

namespace pmdata::exporter {

// Minimal Apache Parquet v1 writer: one row group, PLAIN encoding, no
// compression, all columns REQUIRED.
//
// ponytail: hand-rolled rather than linking Arrow, which is a multi-gigabyte
// build for what is a few hundred lines of Thrift compact encoding here. The
// round-trip is checked against pyarrow in the test suite. If predicate
// push-down, dictionary encoding or multi-row-group output is ever needed,
// replace this file with Arrow rather than growing it.
bool write_parquet(const Table& table, const std::filesystem::path& path, std::string* error);

}  // namespace pmdata::exporter
