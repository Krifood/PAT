#!/usr/bin/env python3
"""Convert one session of VMC dev_*_pkg_*__*__Day_*.txt tables to PAT."""

import argparse
from collections import Counter
from decimal import Decimal, InvalidOperation
import hashlib
import json
from pathlib import Path
import re
import struct
from tempfile import TemporaryDirectory
import zlib


FILE_NAME = re.compile(r"dev_(\d+)_pkg_(\d+)__(.+)__Day_(\d+)\.txt", re.I)
TYPES = {
    "i8": ("b", "int8"), "u8": ("B", "uint8"),
    "i16": ("h", "int16"), "u16": ("H", "uint16"),
    "i32": ("i", "int32"), "u32": ("I", "uint32"),
    "i64": ("q", "int64"), "u64": ("Q", "uint64"),
    "r16": ("d", "float64"), "r32": ("d", "float64"), "r64": ("d", "float64"),
}


def write_table(source, match, stream_id, output, index, skip_invalid):
    device, packet, topic, day = match.groups()
    if not 0 <= int(device) <= 255 or not 0 <= int(packet) <= 255:
        raise ValueError(f"{source.name}: device and packet numbers must fit the VMC message ID")
    message_id = f"0X{(int(packet) << 8) | int(device):04X}"
    group = f"{topic.upper()} [{message_id}]"
    with source.open("rb") as rows:
        heading = rows.readline().decode("utf-8-sig").strip()
        if "Output Generated Time:" not in heading:
            raise ValueError(f"{source.name}: missing VMC table header")
        declared = int(rows.readline())
        columns = rows.readline().decode("ascii").split()
        if declared != len(columns):
            raise ValueError(f"{source.name}: column count differs from header")
        fields, codes, parsers, used_names = [], [], [], set()
        offset = 0
        time_columns = []
        for column, spec in enumerate(columns):
            raw_name, source_type = spec.rsplit("@", 1)
            if not raw_name or source_type not in TYPES:
                raise ValueError(f"{source.name}: unsupported column {spec}")
            code, value_type = TYPES[source_type]
            name = raw_name
            suffix = 2
            while name in used_names:
                name = f"{raw_name}_{suffix}"
                suffix += 1
            used_names.add(name)
            if raw_name.lower() == "systime":
                time_columns.append(column)
            fields.append(dict(name=name, source_name=raw_name, source_type=source_type,
                               value_type=value_type, byte_offset=offset, group=group,
                               unit="s" if raw_name.lower() == "systime" else ""))
            codes.append(code)
            parsers.append(float if code == "d" else int)
            offset += struct.calcsize("<" + code)
        if len(time_columns) != 1 or offset > 65536:
            raise ValueError(f"{source.name}: expected one systime column and at most 65536 payload bytes")
        clock = time_columns[0]
        record = struct.Struct("<QIHB" + "".join(codes))
        chunk = bytearray()
        faults = Counter()
        examples = []
        accepted = chunk_count = 0
        first_tick = last_tick = 0

        def flush():
            nonlocal chunk_count
            if not chunk_count:
                return
            position = output.tell()
            checksum = zlib.crc32(chunk)
            first_sequence = accepted - chunk_count
            output.write(struct.pack("<4sHHIIIIQQQII", b"PCHK", 56, 0, stream_id, 0,
                                     chunk_count, offset, first_tick, last_tick,
                                     first_sequence, len(chunk), checksum))
            output.write(chunk)
            index.extend(struct.pack("<QIIQQQIIIIII", position, stream_id, 0, first_tick,
                                     last_tick, first_sequence, chunk_count, offset,
                                     len(chunk), 0, checksum, 0))
            chunk.clear()
            chunk_count = 0

        for line_number, line in enumerate(rows, 4):
            values = line.split()
            if not values:
                continue
            try:
                if len(values) != declared:
                    raise ValueError("column_count")
                tick_value = Decimal(values[clock].decode("ascii")) * 1_000_000_000
                if not tick_value.is_finite() or not 0 <= tick_value < 2**64 or tick_value != int(tick_value):
                    raise ValueError("invalid_systime")
                tick = int(tick_value)
                if accepted and tick < last_tick:
                    raise ValueError("systime_reversal")
                parsed = [parse(value) for parse, value in zip(parsers, values)]
                packed = record.pack(tick, chunk_count, 0, 0, *parsed)
            except (ValueError, InvalidOperation, OverflowError, struct.error) as exc:
                reason = str(exc) if str(exc) in {"column_count", "invalid_systime", "systime_reversal"} else "invalid_value"
                if not skip_invalid:
                    raise ValueError(f"{source.name}:{line_number}: {reason}") from exc
                faults[reason] += 1
                if len(examples) < 20:
                    examples.append(dict(line=line_number, reason=reason))
                continue
            if not chunk_count:
                first_tick = tick
            last_tick = tick
            chunk.extend(packed)
            chunk_count += 1
            accepted += 1
            if len(chunk) >= 1024 * 1024:
                flush()
        flush()
    stream = dict(stream_id=stream_id, name=topic, source_message_id=message_id, payload_length=offset,
                  endianness="little", source_format=" ".join(columns), signals=fields)
    report = dict(source_file=source.name, source_header=heading, stream_id=stream_id,
                  day=day, record_count=accepted, skipped_rows=sum(faults.values()),
                  fault_counts=dict(faults), fault_examples=examples)
    return stream, report


def convert(folder, output_base, skip_invalid=False):
    sources = [(path, FILE_NAME.fullmatch(path.name)) for path in sorted(folder.iterdir()) if path.is_file()]
    sources = [(path, match) for path, match in sources if match]
    if not sources or len({match[4] for _, match in sources}) != 1:
        raise ValueError("Provide a directory of dev_* tables from one session/day")
    binary = output_base.with_name(output_base.name + ".patbin")
    template = output_base.with_name(output_base.name + ".json")
    if not binary.parent.is_dir():
        raise ValueError("Output parent directory must exist")
    if binary.exists() or template.exists():
        raise ValueError("Output already exists; choose a new output basename")
    streams, reports, index = [], [], bytearray()
    with TemporaryDirectory(dir=binary.parent, prefix=".pat-tables-") as stage:
        stage_binary = Path(stage) / binary.name
        stage_template = Path(stage) / template.name
        with stage_binary.open("wb") as output:
            output.write(bytes(64))
            for stream_id, (source, match) in enumerate(sources, 1):
                stream, report = write_table(source, match, stream_id, output, index, skip_invalid)
                reports.append(report)
                streams.append(stream)
                print(f'{source.name}: {report["record_count"]} rows, {report["skipped_rows"]} skipped', flush=True)
            if not index or len(index) + 16 > 32 * 1024 * 1024:
                raise ValueError("No usable records or PAT index exceeds 32 MiB")
            layout = hashlib.sha256(json.dumps(streams, sort_keys=True).encode()).digest()
            position = output.tell()
            entries = len(index) // 64
            index_header = struct.pack("<4sHHII", b"PIDX", 1, 64, entries, 0)
            output.write(index_header)
            output.write(index)
            output.write(struct.pack("<4sQI", b"PEND", position, zlib.crc32(index, zlib.crc32(index_header))))
            output.seek(0)
            output.write(struct.pack("<8sHHI32sQII", b"PATMBIN1", 1, 64, 0, layout, position, entries, len(streams)))
        definition = dict(
            schema_version=3, template_id=f"vmc_tables_{layout.hex()[:12]}",
            storage=dict(kind="indexed_stream_chunks", version=1, layout_sha256=layout.hex(),
                         data_file=binary.name),
            timestamp=dict(value_type="uint64", unit="s", scale=1e-9),
            streams=streams,
            source_segments=[dict(segment_id=0, source_file=folder.name, source_kind="vmc_decoded_tables",
                                  record_count=sum(r["record_count"] for r in reports), source_tables=reports)],
        )
        stage_template.write_text(json.dumps(definition, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        # Publish without overwriting existing files, including a concurrent conversion.
        binary.hardlink_to(stage_binary)
        try:
            template.hardlink_to(stage_template)
        except BaseException:
            binary.unlink()
            raise
    print(f"{len(streams)} streams ({sum(not r['record_count'] for r in reports)} empty), "
          f"{sum(r['record_count'] for r in reports)} rows, "
          f"{sum(r['skipped_rows'] for r in reports)} skipped")
    print(template)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("output_base", type=Path)
    parser.add_argument("--skip-invalid", action="store_true", help="skip and report invalid rows instead of stopping")
    args = parser.parse_args()
    try:
        convert(args.folder, args.output_base, args.skip_invalid)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")
