#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "exporter/table.h"

namespace pmdata::exporter {

// Minimal XLSX writer: one worksheet per table, inline strings, deflate-
// compressed OOXML package.
//
// ponytail: XLSX is a zip of XML, and zlib is already linked, so this is a
// couple of hundred lines instead of another dependency. It is intentionally
// output-only and has no styling; XLSX is an export convenience, never the
// storage format.
bool write_xlsx(const std::vector<Table>& sheets, const std::filesystem::path& path,
                std::string* error);

}  // namespace pmdata::exporter
