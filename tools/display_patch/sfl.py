"""Access to the shared Yaesu SFL codec.

``yaesu_ft710_firmware.py`` remains the single source of truth for the SFL
byte format (43-byte subtraction cipher and salted CRC-32 tag line).  It lives
at the repository root in the main tree and in ``tools/`` in the published
mirror, so locate it by walking up from this package.
"""
import os
import sys
from dataclasses import dataclass

from .errors import PatchError


def _find_codec_dir(start):
    d = os.path.abspath(start)
    while True:
        if os.path.exists(os.path.join(d, "yaesu_ft710_firmware.py")):
            return d
        parent = os.path.dirname(d)
        if parent == d:
            raise PatchError("yaesu_ft710_firmware.py not found (shared SFL codec)")
        d = parent


_CODEC_DIR = _find_codec_dir(os.path.dirname(os.path.abspath(__file__)))
if _CODEC_DIR not in sys.path:
    sys.path.insert(0, _CODEC_DIR)

from yaesu_ft710_firmware import (  # noqa: E402
    HEADER_SIZE,
    PAYLOAD_OFFSET,
    YaesuFirmwareError,
    create_sfl_record,
    decode_sfl_payload,
    encode_sfl_payload,
    parse_header,
    sfl_checksum,
)

__all__ = [
    "HEADER_SIZE",
    "PAYLOAD_OFFSET",
    "StockImage",
    "create_sfl_record",
    "decode_sfl_payload",
    "encode_sfl_payload",
    "read_stock",
    "sfl_checksum",
    "write_patched",
]


@dataclass
class StockImage:
    """A decoded stock DISPLAY image and the metadata used to validate it."""

    raw: bytes
    image: bytearray
    record_type: str
    version: str
    size: int
    tag_crc: int

    @property
    def payload(self):
        return self.raw[PAYLOAD_OFFSET:]


def read_stock(path, profile):
    """Read and validate a stock DISPLAY SFL for ``profile``.

    Checks the container tag/record type and the DISPLAY firmware version so a
    wrong-radio or wrong-release image fails before any bytes are modified.
    """
    try:
        with open(path, "rb") as f:
            raw = f.read()
    except OSError as exc:
        raise PatchError(f"cannot read input SFL: {exc}") from exc

    if len(raw) < PAYLOAD_OFFSET:
        raise PatchError("input is too small for an SFL file")

    fields = raw[HEADER_SIZE:PAYLOAD_OFFSET].decode("ascii", "replace").split()
    if len(fields) < 3:
        raise PatchError("input has an invalid SFL record line")
    record_type = fields[0]
    if record_type != profile.record_type:
        raise PatchError(
            f"input is not a DISPLAY SFL for {profile.display_name}: "
            f"record type {record_type!r}, expected {profile.record_type!r}")

    try:
        header = parse_header(raw)
    except YaesuFirmwareError as exc:
        raise PatchError(f"invalid SFL header: {exc}") from exc
    version = header.firmware_version
    if version != profile.display_version:
        raise PatchError(
            f"wrong DISPLAY version for {profile.display_name}: "
            f"expected {profile.display_version}, found {version or 'unknown'}")

    try:
        size = int(fields[1])
        tag_crc = int(fields[2], 16)
    except ValueError as exc:
        raise PatchError(f"input has an invalid SFL record line: {exc}") from exc

    return StockImage(
        raw=raw,
        image=bytearray(decode_sfl_payload(raw[PAYLOAD_OFFSET:])),
        record_type=record_type,
        version=version,
        size=size,
        tag_crc=tag_crc,
    )


def write_patched(path, stock, image):
    """Re-encode ``image``, update the tag line/CRC and write ``path``."""
    encoded = encode_sfl_payload(bytes(image))
    crc = sfl_checksum(encoded)
    record = create_sfl_record(
        stock.record_type, len(encoded) + PAYLOAD_OFFSET, f"{crc:08X}")

    try:
        with open(path, "wb") as f:
            f.write(stock.raw[:HEADER_SIZE])
            f.write(record)
            f.write(encoded)
    except OSError as exc:
        raise PatchError(f"cannot write output SFL: {exc}") from exc

    return len(encoded) + PAYLOAD_OFFSET, crc
