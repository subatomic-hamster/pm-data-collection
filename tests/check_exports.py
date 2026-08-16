#!/usr/bin/env python3
"""Validate pmdata's hand-written Parquet and XLSX output with third-party readers.

The C++ suite writes the files; this checks that tools nobody on this project
controls can actually read them. Run by CTest as `pmdata_export_formats`.
"""

import sys
from pathlib import Path


def fail(message):
    print(f"FAIL: {message}", file=sys.stderr)
    sys.exit(1)


def check_parquet(directory):
    import pyarrow.parquet as pq

    trades = pq.read_table(directory / "capture-trades.parquet")
    if trades.num_rows != 4:
        fail(f"trades.parquet has {trades.num_rows} rows, expected 4")

    names = trades.schema.names
    for required in ("source_timestamp", "capture_sequence", "price", "size"):
        if required not in names:
            fail(f"trades.parquet is missing column {required}")

    columns = trades.to_pydict()
    # Prices must survive as exact decimal strings, not floats.
    if columns["price"][0] != "0.41":
        fail(f"price round-trip changed: {columns['price'][0]!r}")
    if str(trades.schema.field("price").type) != "string":
        fail("price column is not a string")
    if str(trades.schema.field("capture_sequence").type) != "int64":
        fail("capture_sequence column is not int64")
    if columns["capture_sequence"] != sorted(columns["capture_sequence"]):
        fail("capture_sequence is not ordered")

    events = pq.read_table(directory / "capture-events.parquet")
    if events.num_rows != 27:
        fail(f"events.parquet has {events.num_rows} rows, expected 27")

    bbo = pq.read_table(directory / "capture-bbo.parquet")
    if bbo.num_rows == 0:
        fail("bbo.parquet is empty")

    print(f"parquet ok: trades={trades.num_rows} events={events.num_rows} bbo={bbo.num_rows}")


def check_xlsx(directory):
    import openpyxl

    workbook = openpyxl.load_workbook(directory / "capture.xlsx")
    if workbook.sheetnames != ["trades", "candles"]:
        fail(f"unexpected sheets: {workbook.sheetnames}")

    sheet = workbook["trades"]
    if sheet.max_row != 5:  # header + 4 trades
        fail(f"trades sheet has {sheet.max_row} rows, expected 5")

    header = [cell.value for cell in sheet[1]]
    if "price" not in header:
        fail("trades sheet has no price column")

    price = sheet.cell(row=2, column=header.index("price") + 1).value
    if price != "0.41":
        fail(f"price cell round-trip changed: {price!r}")

    sequence = sheet.cell(row=2, column=header.index("capture_sequence") + 1).value
    if not isinstance(sequence, int):
        fail(f"capture_sequence should be numeric, got {type(sequence)}")

    print(f"xlsx ok: sheets={workbook.sheetnames} rows={sheet.max_row}")


def main():
    if len(sys.argv) != 2:
        fail("usage: check_exports.py <export-directory>")
    directory = Path(sys.argv[1])
    if not directory.is_dir():
        fail(f"{directory} does not exist; run the C++ tests first")

    check_parquet(directory)
    check_xlsx(directory)
    print("export format validation passed")


if __name__ == "__main__":
    main()
