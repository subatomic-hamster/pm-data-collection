#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "exporter/views.h"

namespace pmdata::exporter {

enum class Format { kJson, kJsonLines, kCsv, kParquet, kXlsx };

std::optional<Format> format_from_string(std::string_view name);
const char* to_string(Format f);
const char* extension_for(Format f);

struct ExportRequest {
  std::filesystem::path input;  // capture directory or .pmdf file
  std::vector<View> views{View::kEvents};
  Format format = Format::kJson;
  std::filesystem::path output;  // file, or directory when several views are written
  ViewOptions options;
  bool overwrite = false;
};

// Exports are derived artefacts; the PMDF capture stays authoritative. XLSX
// writes one workbook with a sheet per view, every other format writes one
// file per view.
bool run_export(const ExportRequest& request, std::vector<std::filesystem::path>* written,
                std::string* error);

// Single-table writers, exposed for tests.
bool write_json(const Table& table, const std::filesystem::path& path, bool lines,
                std::string* error);
bool write_csv(const Table& table, const std::filesystem::path& path, std::string* error);

}  // namespace pmdata::exporter
