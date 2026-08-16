#include "exporter/xlsx.h"

#include <zlib.h>

#include <cstdio>
#include <cstring>

#include "core/hash.h"

namespace pmdata::exporter {
namespace {

template <typename T>
void append_le(std::string* out, T value) {
  char buf[sizeof(T)];
  std::memcpy(buf, &value, sizeof(T));
  out->append(buf, sizeof(T));
}

// Raw deflate (zip method 8 expects no zlib wrapper).
bool deflate_raw(const std::string& input, std::string* output) {
  z_stream zs{};
  if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
    return false;
  }
  zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
  zs.avail_in = static_cast<uInt>(input.size());

  std::string buffer(std::max<std::size_t>(input.size() / 2 + 1024, 4096), '\0');
  output->clear();
  int rc = Z_OK;
  do {
    zs.next_out = reinterpret_cast<Bytef*>(buffer.data());
    zs.avail_out = static_cast<uInt>(buffer.size());
    rc = deflate(&zs, Z_FINISH);
    if (rc == Z_STREAM_ERROR) {
      deflateEnd(&zs);
      return false;
    }
    output->append(buffer.data(), buffer.size() - zs.avail_out);
  } while (rc != Z_STREAM_END);
  deflateEnd(&zs);
  return true;
}

struct ZipEntry {
  std::string name;
  std::string compressed;
  std::uint32_t crc = 0;
  std::uint32_t uncompressed_size = 0;
  std::uint32_t offset = 0;
};

class ZipBuilder {
 public:
  bool add(const std::string& name, const std::string& content) {
    ZipEntry entry;
    entry.name = name;
    entry.crc = crc32_bytes(content.data(), content.size());
    entry.uncompressed_size = static_cast<std::uint32_t>(content.size());
    if (!deflate_raw(content, &entry.compressed)) return false;
    entry.offset = static_cast<std::uint32_t>(body_.size());

    append_le<std::uint32_t>(&body_, 0x04034b50);
    append_le<std::uint16_t>(&body_, 20);  // version needed
    append_le<std::uint16_t>(&body_, 0);   // flags
    append_le<std::uint16_t>(&body_, 8);   // deflate
    append_le<std::uint16_t>(&body_, 0);   // mod time
    append_le<std::uint16_t>(&body_, 0x21);  // mod date (1980-01-01)
    append_le<std::uint32_t>(&body_, entry.crc);
    append_le<std::uint32_t>(&body_, static_cast<std::uint32_t>(entry.compressed.size()));
    append_le<std::uint32_t>(&body_, entry.uncompressed_size);
    append_le<std::uint16_t>(&body_, static_cast<std::uint16_t>(name.size()));
    append_le<std::uint16_t>(&body_, 0);
    body_ += name;
    body_ += entry.compressed;

    entries_.push_back(std::move(entry));
    return true;
  }

  std::string finish() {
    const std::uint32_t directory_offset = static_cast<std::uint32_t>(body_.size());
    for (const auto& e : entries_) {
      append_le<std::uint32_t>(&body_, 0x02014b50);
      append_le<std::uint16_t>(&body_, 20);  // version made by
      append_le<std::uint16_t>(&body_, 20);  // version needed
      append_le<std::uint16_t>(&body_, 0);
      append_le<std::uint16_t>(&body_, 8);
      append_le<std::uint16_t>(&body_, 0);
      append_le<std::uint16_t>(&body_, 0x21);
      append_le<std::uint32_t>(&body_, e.crc);
      append_le<std::uint32_t>(&body_, static_cast<std::uint32_t>(e.compressed.size()));
      append_le<std::uint32_t>(&body_, e.uncompressed_size);
      append_le<std::uint16_t>(&body_, static_cast<std::uint16_t>(e.name.size()));
      append_le<std::uint16_t>(&body_, 0);  // extra
      append_le<std::uint16_t>(&body_, 0);  // comment
      append_le<std::uint16_t>(&body_, 0);  // disk
      append_le<std::uint16_t>(&body_, 0);  // internal attrs
      append_le<std::uint32_t>(&body_, 0);  // external attrs
      append_le<std::uint32_t>(&body_, e.offset);
      body_ += e.name;
    }
    const std::uint32_t directory_size = static_cast<std::uint32_t>(body_.size()) - directory_offset;

    append_le<std::uint32_t>(&body_, 0x06054b50);
    append_le<std::uint16_t>(&body_, 0);
    append_le<std::uint16_t>(&body_, 0);
    append_le<std::uint16_t>(&body_, static_cast<std::uint16_t>(entries_.size()));
    append_le<std::uint16_t>(&body_, static_cast<std::uint16_t>(entries_.size()));
    append_le<std::uint32_t>(&body_, directory_size);
    append_le<std::uint32_t>(&body_, directory_offset);
    append_le<std::uint16_t>(&body_, 0);
    return std::move(body_);
  }

 private:
  std::string body_;
  std::vector<ZipEntry> entries_;
};

std::string xml_escape(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&apos;"; break;
      default:
        // XLSX forbids most control characters.
        if (static_cast<unsigned char>(c) >= 0x20 || c == '\t' || c == '\n') out.push_back(c);
    }
  }
  return out;
}

std::string column_ref(std::size_t index) {
  std::string ref;
  ++index;
  while (index > 0) {
    const std::size_t rem = (index - 1) % 26;
    ref.insert(ref.begin(), static_cast<char>('A' + rem));
    index = (index - 1) / 26;
  }
  return ref;
}

std::string sheet_name(const Table& table, std::size_t index) {
  std::string name = table.name().empty() ? "Sheet" + std::to_string(index + 1) : table.name();
  if (name.size() > 31) name = name.substr(0, 31);
  return name;
}

std::string build_sheet(const Table& table) {
  std::string xml =
      "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
      "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheetData>";

  xml += "<row r=\"1\">";
  for (std::size_t c = 0; c < table.column_count(); ++c) {
    xml += "<c r=\"" + column_ref(c) + "1\" t=\"inlineStr\"><is><t>" +
           xml_escape(table.columns()[c].name) + "</t></is></c>";
  }
  xml += "</row>";

  const std::size_t rows = table.row_count();
  for (std::size_t r = 0; r < rows; ++r) {
    xml += "<row r=\"" + std::to_string(r + 2) + "\">";
    for (std::size_t c = 0; c < table.column_count(); ++c) {
      const auto& column = table.columns()[c];
      const std::string ref = column_ref(c) + std::to_string(r + 2);
      if (column.type == ColumnType::kInt64 || column.type == ColumnType::kDouble) {
        xml += "<c r=\"" + ref + "\"><v>" + table.text_at(r, c) + "</v></c>";
      } else if (column.type == ColumnType::kBool) {
        xml += "<c r=\"" + ref + "\" t=\"b\"><v>" + (column.bools[r] != 0 ? "1" : "0") + "</v></c>";
      } else {
        xml += "<c r=\"" + ref + "\" t=\"inlineStr\"><is><t>" + xml_escape(table.text_at(r, c)) +
               "</t></is></c>";
      }
    }
    xml += "</row>";
  }
  xml += "</sheetData></worksheet>";
  return xml;
}

}  // namespace

bool write_xlsx(const std::vector<Table>& sheets, const std::filesystem::path& path,
                std::string* error) {
  if (sheets.empty()) {
    if (error != nullptr) *error = "no sheets to write";
    return false;
  }

  ZipBuilder zip;

  std::string content_types =
      "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
      "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
      "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
      "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
      "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-"
      "officedocument.spreadsheetml.sheet.main+xml\"/>";
  for (std::size_t i = 0; i < sheets.size(); ++i) {
    content_types += "<Override PartName=\"/xl/worksheets/sheet" + std::to_string(i + 1) +
                     ".xml\" ContentType=\"application/vnd.openxmlformats-officedocument."
                     "spreadsheetml.worksheet+xml\"/>";
  }
  content_types += "</Types>";
  if (!zip.add("[Content_Types].xml", content_types)) return false;

  if (!zip.add("_rels/.rels",
               "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
               "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
               "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/"
               "2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>")) {
    return false;
  }

  std::string workbook =
      "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
      "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
      "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"><sheets>";
  std::string workbook_rels =
      "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
      "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
  for (std::size_t i = 0; i < sheets.size(); ++i) {
    const std::string id = "rId" + std::to_string(i + 1);
    workbook += "<sheet name=\"" + xml_escape(sheet_name(sheets[i], i)) + "\" sheetId=\"" +
                std::to_string(i + 1) + "\" r:id=\"" + id + "\"/>";
    workbook_rels += "<Relationship Id=\"" + id +
                     "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/"
                     "relationships/worksheet\" Target=\"worksheets/sheet" +
                     std::to_string(i + 1) + ".xml\"/>";
  }
  workbook += "</sheets></workbook>";
  workbook_rels += "</Relationships>";

  if (!zip.add("xl/workbook.xml", workbook)) return false;
  if (!zip.add("xl/_rels/workbook.xml.rels", workbook_rels)) return false;
  for (std::size_t i = 0; i < sheets.size(); ++i) {
    if (!zip.add("xl/worksheets/sheet" + std::to_string(i + 1) + ".xml", build_sheet(sheets[i]))) {
      return false;
    }
  }

  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (f == nullptr) {
    if (error != nullptr) *error = "cannot open " + path.string();
    return false;
  }
  const std::string data = zip.finish();
  const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
  std::fclose(f);
  if (!ok && error != nullptr) *error = "short write";
  return ok;
}

}  // namespace pmdata::exporter
