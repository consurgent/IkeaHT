#!/usr/bin/env python3
# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0
"""Derive the ten count-by-key columns from local files listed in bench/Inputs.md."""

import argparse
import array
import gzip
import hashlib
import itertools
import lzma
import struct
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ROWS = 2_500_000
MASK = (1 << 64) - 1


def expected_columns():
    index = ROOT / "bench/columns.sha256"
    return {
        Path(file).stem: digest
        for digest, file in (line.split() for line in index.read_text().splitlines())
    }


def object_id(key):
    # FNV-1a on the bytes in the file, then the SplitMix64 finalizer.
    x = 14695981039346656037
    for b in key:
        x = ((x ^ b) * 1099511628211) & MASK
    x = ((x ^ (x >> 30)) * 0xBF58476D1CE4E5B9) & MASK
    x = ((x ^ (x >> 27)) * 0x94D049BB133111EB) & MASK
    return x ^ (x >> 31)


def project(name, files):
    if name.startswith("cluster"):
        try:
            from compression import zstd
        except ImportError:
            import zstandard as zstd

        with zstd.open(files / f"{name}.sort.zst", "rb") as f:
            for row in f:
                fields = row.split(b",", 5)
                if len(fields) == 6:
                    yield object_id(fields[1])
    elif name in ("address", "user"):
        col, mask = (7, 0xFFFFFFFF) if name == "address" else (10, MASK)
        with lzma.open(files / "hits_v1.tsv.xz") as f:
            for row in f:
                if row.count(b"\t") >= 118:
                    yield int(row.split(b"\t", col + 1)[col]) & mask
    elif name in ("patent", "pair"):
        source = "cit-Patents" if name == "patent" else "sx-stackoverflow"
        with gzip.open(files / (source + ".txt.gz")) as f:
            for row in f:
                if row[:1].isdigit():
                    a, b = map(int, row.split()[:2])
                    yield b if name == "patent" else (a << 23) | (b & 0x7FFFFF)
    elif name == "wiki":
        with (
            zipfile.ZipFile(files / "enwik8.zip") as archive,
            archive.open("enwik8") as f,
        ):
            raw = f.read(ROWS + 7)
            unpack = struct.Struct(">Q").unpack_from
            for i in range(len(raw) - 7):
                yield unpack(raw, i)[0]
    elif name == "taxi":
        import duckdb

        parquet = files / "yellow_tripdata_2024-01.parquet"
        if not parquet.is_file():
            raise FileNotFoundError(parquet)
        # Preserve Parquet row order. The hour is relative to the Unix
        # epoch, with the local clock read directly from the timestamp.
        with duckdb.connect() as conn:
            trips = conn.execute(
                """SELECT epoch(tpep_pickup_datetime)::BIGINT AS t,
                          PULocationID::BIGINT, DOLocationID::BIGINT
                   FROM read_parquet(?)
                   WHERE t > 0 AND PULocationID IS NOT NULL AND DOLocationID IS NOT NULL
                   LIMIT ?""",
                [str(parquet), ROWS],
            )
            while batch := trips.fetchmany(8192):
                for timestamp, pickup, dropoff in batch:
                    yield (
                        ((pickup & 511) << 25)
                        | ((dropoff & 511) << 16)
                        | ((timestamp // 3600) & 65535)
                    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "sources", type=Path, help="Local directory of compressed sources"
    )
    parser.add_argument(
        "names", nargs="*", help="Column names, e.g. wiki pair. Default all ten."
    )
    parser.add_argument("--out", type=Path, default=ROOT / "build/columns")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    expected = expected_columns()
    if set(args.names).difference(expected):
        parser.error("choose from " + ", ".join(expected))
    for name in args.names or expected:
        data = array.array("Q", itertools.islice(project(name, args.sources), ROWS))
        if sys.byteorder == "big":
            data.byteswap()
        if len(data) != ROWS or hashlib.sha256(data).hexdigest() != expected[name]:
            sys.exit(
                f"{name}: expected the published projection of {ROWS:,} rows. Check the source edition."
            )
        dest = args.out / (name + ".u64")
        dest.write_bytes(data)
        print(f"{dest} verified", flush=True)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ImportError, ValueError, EOFError) as e:
        sys.exit(f"columns: {e}")
