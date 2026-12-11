#!/usr/bin/env python3
"""
Yaesu SFL Firmware Analysis and Extraction Tool

This tool analyzes, extracts, and repacks Yaesu HF Radio firmware files (.SFL format).

Supported Devices:
==================
- FT-710 HF Radio (MAIN, DISPLAY, IFDSP, SDR firmware)
- SCU-LAN10 Network Adapter (LAN firmware)

FT-710 Firmware Components:
- MAIN CPU Firmware (FT-710_MAIN_*.SFL) - Main processor firmware (type: MC)
- PANEL/DISPLAY CPU Firmware (FT-710_DISPLAY_*.SFL) - Display controller (type: PC)
- IFDSP Firmware (FT-710_IFDSP_*.SFL) - IF DSP processor (type: ID)
- SDR Firmware (FT-710_SDR_*.SFL) - Software Defined Radio processor (type: SR)

SCU-LAN10 Firmware:
- LAN Firmware (SCU-LAN10_LAN_*.SFL) - Network adapter firmware (type: LU)

SFL File Format:
================
Offset 0x000-0x1FF: ASCII Header (512 bytes)
    - Product name, file name, firmware version, date, copyright
    - Bordered with asterisks (*)

Offset 0x200-0x23F: Data Record Line (64 bytes)
    - Type code: MC (Main CPU), PC (Panel CPU), SR (SDR), ID (IFDSP), LU (LAN Unit)
    - File size (decimal)
    - Checksum (8-char hex, algorithm not yet identified)

Offset 0x240+: Encoded Payload

Payload Encoding (all firmware types):
======================================
The payload is encoded with a byte-wise subtraction using a 43-byte key that is
a permutation of the values 1..43:

    encoded[i] = (plaintext[i] + SECRET_KEY[i % 43]) & 0xFF
    plaintext[i] = (encoded[i] - SECRET_KEY[i % 43]) & 0xFF

This was independently reverse-engineered by the `sparerib` project and is
confirmed here against every FT-710 and SCU-LAN10 component. It is NOT DES/AES.

After decoding, each component has its own container:
  * MC (MAIN)    -> ASCII Motorola S-Records (S0 header + S3 data + S7 end)
  * SR (SDR)     -> ASCII hexadecimal text of the SDR/FPGA image
  * ID (IFDSP)   -> raw binary firmware image
  * PC (DISPLAY) -> raw binary ARM (Cortex-M) firmware image
  * LU (LAN)     -> a ZIP archive (prefix line + PKZIP entries such as image.ub)

Author: GitHub Copilot
"""

import os
import sys
import struct
import argparse
import hashlib
import math
import io
import re
import zipfile
import zlib

from collections import Counter
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path
from typing import Optional, Tuple, List, Dict, Any


# Header structure constants
HEADER_SIZE = 0x200  # 512 bytes
RECORD_LINE_SIZE = 0x40  # 64 bytes
PAYLOAD_OFFSET = 0x240  # 576 bytes total header

# The 43-byte subtraction key used by every Yaesu SFL payload observed.
# It is a permutation of 1..43. Credit: ratmandu/sparerib.
SFL_SECRET_KEY = [
    30, 39, 27, 18, 17, 22, 25, 23, 36, 37, 41, 28, 13, 11, 6, 4, 3, 1, 2,
    5, 7, 12, 14, 15, 24, 29, 32, 34, 42, 43, 8, 9, 10, 16, 19, 20, 21, 26,
    31, 33, 40, 35, 38,
]
SECRET_KEY_LEN = len(SFL_SECRET_KEY)

# Tag-line checksum: CRC-32/ISO-HDLC over the *encoded* payload, continued over
# this 4-byte salt (little-endian word 0x139EECA6). Recovered from the DISPLAY
# loader (VMA 0x20114A64 in DISPLAY V01-08) and confirmed against all four
# FT-710 files. Equivalent to zlib.crc32(SALT, zlib.crc32(encoded_payload)).
SFL_CRC_SALT = bytes.fromhex("a6ec9e13")


def sfl_checksum(encoded_payload: bytes) -> int:
    """Return the 32-bit tag-line checksum for an encoded SFL payload."""
    return zlib.crc32(SFL_CRC_SALT, zlib.crc32(encoded_payload)) & 0xFFFFFFFF


@dataclass
class SFLHeader:
    """Represents the parsed SFL file header."""
    firmware_type: str  # e.g., "MAIN CPU FIRMWARE", "PANEL CPU FIRMWARE"
    file_name: str
    product_name: str
    firmware_version: str
    date: str
    copyright: str
    raw_header: bytes


@dataclass
class SFLRecord:
    """Represents the data record line."""
    type_code: str  # MC, PC, SR, ID, LU
    size: int
    checksum: str
    raw_record: bytes


@dataclass
class SFLFile:
    """Represents a complete parsed SFL file."""
    header: SFLHeader
    record: SFLRecord
    payload: bytes
    file_path: str

    @property
    def payload_size(self) -> int:
        return len(self.payload)


class YaesuFirmwareError(Exception):
    """Base exception for firmware parsing errors."""
    pass


class InvalidSFLFileError(YaesuFirmwareError):
    """Raised when a file is not a valid SFL file."""
    pass


# ---------------------------------------------------------------------------
# Parsing
# ---------------------------------------------------------------------------

def parse_header(data: bytes) -> SFLHeader:
    """Parse the ASCII header section of an SFL file."""
    if len(data) < PAYLOAD_OFFSET:
        raise InvalidSFLFileError("File too small to contain valid header")

    header_bytes = data[:HEADER_SIZE]

    if not header_bytes.startswith(b'*' * 16):
        raise InvalidSFLFileError("Invalid SFL header signature")

    header_text = header_bytes.decode('ascii', errors='ignore')
    lines = header_text.split('\r\n')

    firmware_type = ""
    file_name = ""
    product_name = ""
    version = ""
    date = ""
    copyright_text = ""

    for line in lines:
        line = line.strip('* \t')
        if '[FILE NAME]' in line:
            file_name = line.split(':')[-1].strip()
        elif '[PRODUCT NAME]' in line:
            product_name = line.split(':')[-1].strip()
        elif '[FIRM VERSION]' in line:
            version = line.split(':')[-1].strip()
        elif '[DATE]' in line:
            date = line.split(':')[-1].strip()
        elif 'COPYRIGHT' in line:
            copyright_text = line.strip()
        elif 'FIRMWARE' in line and not file_name:
            firmware_type = line.strip()

    return SFLHeader(
        firmware_type=firmware_type,
        file_name=file_name,
        product_name=product_name,
        firmware_version=version,
        date=date,
        copyright=copyright_text,
        raw_header=header_bytes,
    )


def parse_record(data: bytes) -> SFLRecord:
    """Parse the data record line of an SFL file."""
    if len(data) < PAYLOAD_OFFSET:
        raise InvalidSFLFileError("File too small to contain record line")

    record_bytes = data[HEADER_SIZE:PAYLOAD_OFFSET]
    record_text = record_bytes.decode('ascii', errors='ignore').strip()

    parts = record_text.split()
    if len(parts) < 3:
        raise InvalidSFLFileError(f"Invalid record line format: {record_text}")

    type_code = parts[0]
    try:
        size = int(parts[1])
    except ValueError:
        raise InvalidSFLFileError(f"Invalid size in record: {parts[1]}")

    checksum = parts[2]

    return SFLRecord(
        type_code=type_code,
        size=size,
        checksum=checksum,
        raw_record=record_bytes,
    )


def parse_sfl_file(file_path: str) -> SFLFile:
    """Parse a complete SFL firmware file."""
    with open(file_path, 'rb') as f:
        data = f.read()

    header = parse_header(data)
    record = parse_record(data)
    payload = data[PAYLOAD_OFFSET:]

    return SFLFile(
        header=header,
        record=record,
        payload=payload,
        file_path=file_path,
    )


# ---------------------------------------------------------------------------
# Core cipher
# ---------------------------------------------------------------------------

def decode_sfl_payload(payload: bytes) -> bytes:
    """
    Decode an SFL payload with the 43-byte subtraction key.

    plaintext[i] = (payload[i] - SFL_SECRET_KEY[i % 43]) & 0xFF
    """
    return bytes(
        (payload[i] - SFL_SECRET_KEY[i % SECRET_KEY_LEN]) & 0xFF
        for i in range(len(payload))
    )


def encode_sfl_payload(data: bytes) -> bytes:
    """
    Encode a plaintext image into an SFL payload.

    encoded[i] = (data[i] + SFL_SECRET_KEY[i % 43]) & 0xFF
    """
    return bytes(
        (data[i] + SFL_SECRET_KEY[i % SECRET_KEY_LEN]) & 0xFF
        for i in range(len(data))
    )


def xor_with_key(data: bytes, key: bytes) -> bytes:
    """Legacy helper retained for callers that still pass XOR keys."""
    return bytes(data[i] ^ key[i % len(key)] for i in range(len(data)))


# ---------------------------------------------------------------------------
# Container post-processing
# ---------------------------------------------------------------------------

def srec_to_binary(text: bytes) -> Tuple[bytes, int, Optional[int]]:
    """
    Convert Motorola S-Record text into a flat binary image.

    Returns (image, base_address, entry_point). Regions with no records are
    filled with 0xFF. Works for S0/S1/S2/S3/S7/S8/S9 records.
    """
    mem: Dict[int, bytes] = {}
    entry: Optional[int] = None

    for raw_line in text.replace(b'\r\n', b'\n').replace(b'\r', b'\n').split(b'\n'):
        line = raw_line.strip()
        if not line.startswith(b'S') or len(line) < 4:
            continue
        try:
            rec_type = line[:2]
            count = int(line[2:4], 16)
        except ValueError:
            continue

        addr_len = {'S0': 4, 'S1': 4, 'S2': 6, 'S3': 8,
                    'S5': 4, 'S6': 6, 'S7': 8, 'S8': 6, 'S9': 4}.get(
                        rec_type.decode('ascii', 'ignore'))
        if addr_len is None or len(line) < 4 + addr_len:
            continue

        addr = int(line[4:4 + addr_len], 16)
        data = bytes.fromhex(line[4 + addr_len:-2].decode('ascii', 'ignore'))

        if rec_type in (b'S1', b'S2', b'S3'):
            mem[addr] = data
        elif rec_type in (b'S7', b'S8', b'S9'):
            entry = addr

    if not mem:
        return b'', 0, entry

    lo = min(mem)
    hi = max(a + len(b) for a, b in mem.items())
    image = bytearray(b'\xff' * (hi - lo))
    for a, b in mem.items():
        image[a - lo:a - lo + len(b)] = b
    return bytes(image), lo, entry


def hex_text_to_binary(text: bytes) -> bytes:
    """Convert whitespace-separated hexadecimal text into a binary image."""
    cleaned = re.sub(rb'\s+', b'', text)
    if len(cleaned) % 2:
        cleaned = cleaned[:-1]
    return bytes.fromhex(cleaned.decode('ascii', 'ignore'))


def extract_zip_from_decoded(data: bytes) -> Optional[zipfile.ZipFile]:
    """Locate the first ZIP local file header in decoded data and open it."""
    pos = data.find(b'PK\x03\x04')
    if pos < 0:
        return None
    try:
        return zipfile.ZipFile(io.BytesIO(data[pos:]))
    except zipfile.BadZipFile:
        return None


# ---------------------------------------------------------------------------
# Analysis
# ---------------------------------------------------------------------------

def analyze_payload(payload: bytes, record: SFLRecord) -> Dict[str, Any]:
    """Analyze raw payload bytes (entropy, byte distribution, repetition)."""
    analysis: Dict[str, Any] = {
        'size': len(payload),
        'entropy': 0.0,
        'unique_bytes': 0,
        'byte_distribution': {},
        'likely_encoding': 'unknown',
        'has_repetition': False,
        'repetition_period': 0,
    }

    sample = payload[:min(100000, len(payload))]
    freq = Counter(sample)
    analysis['unique_bytes'] = len(freq)
    analysis['byte_distribution'] = dict(freq.most_common(16))

    total = sum(freq.values())
    analysis['entropy'] = -sum(
        (c / total) * math.log2(c / total) for c in freq.values()
    )

    for period in [43, 44, 64, 128, 256]:
        if len(sample) <= period:
            continue
        matches = sum(
            1 for i in range(min(4000, len(sample) - period))
            if sample[i] == sample[i + period]
        )
        if matches > 3900:
            analysis['has_repetition'] = True
            analysis['repetition_period'] = period
            break

    # All observed SFL payloads use the 43-byte subtraction cipher, which
    # randomizes byte statistics. Report entropy of the *encoded* payload but
    # do not imply that the firmware itself is encrypted.
    if analysis['entropy'] < 4.0:
        shape = 'low'
    elif analysis['entropy'] < 6.0:
        shape = 'moderate'
    elif analysis['entropy'] < 7.5:
        shape = 'high'
    else:
        shape = 'very high'
    analysis['likely_encoding'] = (
        f'SFL 43-byte subtraction key ({shape} encoded entropy)'
    )

    return analysis


# ---------------------------------------------------------------------------
# Extraction
# ---------------------------------------------------------------------------

def extract_firmware(sfl_file: SFLFile, output_dir: str) -> str:
    """
    Decode and extract firmware from an SFL file.

    Writes the raw payload, decoded payload, an analysis report, and the
    type-specific firmware artifact(s).
    """
    print(f"\n{'=' * 60}")
    print("Starting firmware extraction...")
    print(f"{'=' * 60}")

    os.makedirs(output_dir, exist_ok=True)
    print(f"[+] Created output directory: {output_dir}")

    base_name = Path(sfl_file.file_path).stem

    print(f"\nAnalyzing payload ({len(sfl_file.payload):,} bytes)...")
    analysis = analyze_payload(sfl_file.payload, sfl_file.record)
    print("[+] Analysis complete")

    print(f"\nDecoding firmware (Type: {sfl_file.record.type_code})...")
    decoded = decode_sfl_payload(sfl_file.payload)
    print("     Using SFL 43-byte subtraction cipher")

    report: List[str] = []

    # Raw payload (for reference)
    raw_path = os.path.join(output_dir, f"{base_name}_raw.bin")
    with open(raw_path, 'wb') as f:
        f.write(sfl_file.payload)
    print(f"[+] Raw payload saved to:   {raw_path}")

    # Decoded payload (cipher removed, container intact)
    decoded_path = os.path.join(output_dir, f"{base_name}_decoded.bin")
    with open(decoded_path, 'wb') as f:
        f.write(decoded)
    print(f"[+] Decoded payload saved:  {decoded_path}")

    type_code = sfl_file.record.type_code
    artifact = None

    if type_code == 'MC':
        # MAIN CPU: Motorola S-Records
        srec_path = os.path.join(output_dir, f"{base_name}_decoded.srec")
        with open(srec_path, 'wb') as f:
            f.write(decoded)
        print(f"[+] S-Record text saved:    {srec_path}")

        image, base, entry = srec_to_binary(decoded)
        if image:
            artifact = os.path.join(output_dir, f"{base_name}_firmware.bin")
            with open(artifact, 'wb') as f:
                f.write(image)
            covered = len(decoded)
            print(f"[+] Firmware image saved:   {artifact}")
            print(f"     Base address : 0x{base:08X}")
            if entry is not None:
                print(f"     Entry point  : 0x{entry:08X}")
            report.append(f"S-Record image size : {len(image)} bytes")
            report.append(f"S-Record base       : 0x{base:08X}")
            report.append(f"S-Record entry      : "
                          f"{'0x%08X' % entry if entry is not None else 'n/a'}")

    elif type_code == 'SR':
        # SDR: ASCII hexadecimal text
        hex_path = os.path.join(output_dir, f"{base_name}_decoded.hex")
        with open(hex_path, 'wb') as f:
            f.write(decoded)
        print(f"[+] Hex text saved:         {hex_path}")

        try:
            image = hex_text_to_binary(decoded)
            artifact = os.path.join(output_dir, f"{base_name}_firmware.bin")
            with open(artifact, 'wb') as f:
                f.write(image)
            print(f"[+] Firmware image saved:   {artifact}")
            report.append(f"Hex image size      : {len(image)} bytes")
        except ValueError:
            print("     (decoded payload is not pure hex; kept as text)")

    elif type_code == 'LU':
        # LAN: ZIP archive containing image.ub / BOOT.bin etc.
        zf = extract_zip_from_decoded(decoded)
        if zf is not None:
            extract_dir = os.path.join(output_dir, f"{base_name}_zip")
            os.makedirs(extract_dir, exist_ok=True)
            print(f"[+] ZIP archive detected. Extracting to: {extract_dir}")
            for info in zf.infolist():
                target = os.path.join(extract_dir, info.filename.replace('/', '_'))
                with open(target, 'wb') as f:
                    f.write(zf.read(info))
                print(f"     {info.filename} ({info.file_size:,} bytes)")
                report.append(f"ZIP entry           : {info.filename} "
                              f"({info.file_size} bytes)")
        else:
            print("     (no ZIP archive found in decoded payload)")

    else:
        # IFDSP (ID) and DISPLAY (PC): raw binary firmware
        artifact = os.path.join(output_dir, f"{base_name}_firmware.bin")
        with open(artifact, 'wb') as f:
            f.write(decoded)
        print(f"[+] Firmware image saved:   {artifact}")
        strings = re.findall(rb'[\x20-\x7e]{6,}', decoded[:200000])
        if strings:
            report.append("First strings       : " +
                          ", ".join(s.decode('ascii', 'replace')
                                    for s in strings[:5]))

    # Analysis report
    report_path = os.path.join(output_dir, f"{base_name}_analysis.txt")
    with open(report_path, 'w') as f:
        f.write(f"Firmware Analysis Report: {sfl_file.header.file_name}\n")
        f.write("=" * 60 + "\n\n")
        f.write(f"Type: {sfl_file.header.firmware_type}\n")
        f.write(f"Product: {sfl_file.header.product_name}\n")
        f.write(f"Version: {sfl_file.header.firmware_version}\n")
        f.write(f"Date: {sfl_file.header.date}\n")
        f.write(f"Copyright: {sfl_file.header.copyright}\n\n")
        f.write(f"Record Type Code: {sfl_file.record.type_code}\n")
        f.write(f"Claimed Size: {sfl_file.record.size}\n")
        f.write(f"Checksum: {sfl_file.record.checksum}\n\n")
        f.write("Payload Analysis (encoded):\n")
        f.write(f"  Actual Size: {analysis['size']}\n")
        f.write(f"  Entropy: {analysis['entropy']:.2f} bits/byte\n")
        f.write(f"  Unique Bytes: {analysis['unique_bytes']}\n")
        f.write(f"  Likely Encoding: {analysis['likely_encoding']}\n")
        f.write(f"  Decoded Size: {len(decoded)}\n")
        if report:
            f.write("\nDecoded Artifacts:\n")
            for line in report:
                f.write(f"  {line}\n")
    print(f"[+] Analysis report saved:  {report_path}")

    print(f"\n{'=' * 60}")
    print("Extraction complete!")
    print(f"{'=' * 60}")

    return artifact or decoded_path


# ---------------------------------------------------------------------------
# Repacking
# ---------------------------------------------------------------------------

def create_sfl_header(
    firmware_type: str,
    file_name: str,
    product_name: str,
    version: str,
    date: str,
    copyright_year: str = "2024",
) -> bytes:
    """Create a 512-byte SFL header block."""
    lines = [
        "*" * 62,
        f"*  {firmware_type:<57}*",
        f"*  [FILE NAME]    : {file_name:<39}*",
        f"*  [PRODUCT NAME] : {product_name:<39}*",
        f"*  [FIRM VERSION] : {version:<39}*",
        f"*  [DATE]         : {date:<39}*",
        f"*  COPYRIGHT {copyright_year} YAESU MUSEN CO., LTD.{' ' * 16}*",
        "*" * 62,
    ]

    header = "\r\n".join(lines) + "\r\n"
    header_bytes = header.encode('ascii')
    if len(header_bytes) < HEADER_SIZE:
        header_bytes += b' ' * (HEADER_SIZE - len(header_bytes))
    return header_bytes[:HEADER_SIZE]


def create_sfl_record(type_code: str, size: int, checksum: str) -> bytes:
    """Create a 64-byte SFL record line."""
    record = f"{type_code:<16}{size:<16}{checksum:<16}{' ' * 14}\r\n"
    record_bytes = record.encode('ascii')
    if len(record_bytes) < RECORD_LINE_SIZE:
        record_bytes += b' ' * (RECORD_LINE_SIZE - len(record_bytes))
    return record_bytes[:RECORD_LINE_SIZE]


def repack_sfl(
    input_bin: str,
    output_sfl: str,
    firmware_type: str,
    type_code: str,
    product_name: str = "FT-710",
    version: str = "V01-00",
    date: str = None,
) -> str:
    """
    Create an SFL file from an already-decoded (plaintext) firmware image.

    The SFL payload layer is a simple 43-byte subtraction key, so repacking is
    deterministic. The tag-line checksum is CRC-32 over the encoded payload plus
    the fixed 4-byte salt (see ``sfl_checksum``), so the result is accepted by
    the DISPLAY loader.
    """
    if date is None:
        date = datetime.now().strftime("%Y/%m/%d")

    with open(input_bin, 'rb') as f:
        plaintext = f.read()

    payload = encode_sfl_payload(plaintext)

    checksum = f"{sfl_checksum(payload):08X}"

    file_name = os.path.basename(output_sfl)
    header = create_sfl_header(firmware_type, file_name, product_name,
                               version, date)
    record = create_sfl_record(type_code, len(payload) + PAYLOAD_OFFSET,
                               checksum)

    with open(output_sfl, 'wb') as f:
        f.write(header)
        f.write(record)
        f.write(payload)

    return output_sfl


# ---------------------------------------------------------------------------
# Reporting / CLI
# ---------------------------------------------------------------------------

def print_sfl_info(sfl_file: SFLFile):
    """Print formatted information about an SFL file."""
    print(f"\n{'=' * 60}")
    print(f"File: {sfl_file.file_path}")
    print(f"{'=' * 60}")
    print("\nHeader Information:")
    print(f"  Firmware Type: {sfl_file.header.firmware_type}")
    print(f"  File Name: {sfl_file.header.file_name}")
    print(f"  Product: {sfl_file.header.product_name}")
    print(f"  Version: {sfl_file.header.firmware_version}")
    print(f"  Date: {sfl_file.header.date}")
    print(f"  Copyright: {sfl_file.header.copyright}")
    print("\nRecord Information:")
    print(f"  Type Code: {sfl_file.record.type_code}")
    print(f"  Claimed Size: {sfl_file.record.size:,} bytes")
    print(f"  Checksum: {sfl_file.record.checksum}")
    print("\nPayload:")
    print(f"  Actual Size: {sfl_file.payload_size:,} bytes")
    print(f"  First 32 bytes: {sfl_file.payload[:32].hex()}")


def main():
    """Main entry point."""
    parser = argparse.ArgumentParser(
        description="Yaesu FT-710 / SCU-LAN10 SFL Firmware Tool",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
Examples:
  Analyze all SFL files in a directory:
    python tools/patcher/yaesu_ft710_firmware.py analyze ./firmware/

  Extract firmware from a single file:
    python tools/patcher/yaesu_ft710_firmware.py extract FT-710_MAIN_V0112.SFL -o ./output/

  Create SFL from raw binary (valid salted-CRC-32 tag line):
    python tools/patcher/yaesu_ft710_firmware.py repack firmware.bin output.SFL -t SR
        """,
    )

    subparsers = parser.add_subparsers(dest='command', help='Available commands')

    analyze_parser = subparsers.add_parser('analyze', help='Analyze SFL files')
    analyze_parser.add_argument('input', help='SFL file or directory')
    analyze_parser.add_argument('-v', '--verbose', action='store_true',
                                help='Show detailed analysis')

    extract_parser = subparsers.add_parser('extract', help='Extract firmware from SFL')
    extract_parser.add_argument('input', help='SFL file')
    extract_parser.add_argument('-o', '--output', default='./extracted',
                                help='Output directory')

    repack_parser = subparsers.add_parser('repack', help='Create SFL from binary')
    repack_parser.add_argument('input', help='Plaintext firmware file')
    repack_parser.add_argument('output', help='Output SFL file')
    repack_parser.add_argument('-t', '--type', required=True,
                               choices=['MC', 'PC', 'SR', 'ID', 'LU'],
                               help='Firmware type code')
    repack_parser.add_argument('--product', default='FT-710',
                               help='Product name')
    repack_parser.add_argument('--version', default='V01-00',
                               help='Version string')

    args = parser.parse_args()

    if args.command == 'analyze':
        input_path = Path(args.input)

        if input_path.is_dir():
            sfl_files = list(input_path.glob('*.SFL')) + list(input_path.glob('*.sfl'))
        else:
            sfl_files = [input_path]

        for sfl_path in sfl_files:
            try:
                sfl = parse_sfl_file(str(sfl_path))
                print_sfl_info(sfl)

                if args.verbose:
                    analysis = analyze_payload(sfl.payload, sfl.record)
                    print("\nPayload Analysis:")
                    print(f"  Entropy: {analysis['entropy']:.2f} bits/byte")
                    print(f"  Unique Bytes: {analysis['unique_bytes']}")
                    print(f"  Likely Encoding: {analysis['likely_encoding']}")
            except YaesuFirmwareError as e:
                print(f"Error parsing {sfl_path}: {e}")

    elif args.command == 'extract':
        try:
            print(f"Parsing SFL file: {args.input}")
            sfl = parse_sfl_file(args.input)
            print("[+] File parsed successfully")

            print_sfl_info(sfl)
            extract_firmware(sfl, args.output)

        except YaesuFirmwareError as e:
            print(f"Error: {e}")
            sys.exit(1)

    elif args.command == 'repack':
        fw_types = {
            'MC': 'MAIN CPU FIRMWARE',
            'PC': 'PANEL CPU FIRMWARE',
            'SR': 'SDR FIRMWARE',
            'ID': 'IFDSP FIRMWARE',
            'LU': 'LAN FIRMWARE',
        }

        try:
            output = repack_sfl(
                args.input,
                args.output,
                fw_types[args.type],
                args.type,
                args.product,
                args.version,
            )
            print(f"Created SFL file: {output}")
            print("Tag-line checksum: salted CRC-32 over the encoded payload (valid).")

        except Exception as e:
            print(f"Error: {e}")
            sys.exit(1)

    else:
        parser.print_help()


if __name__ == '__main__':
    main()
