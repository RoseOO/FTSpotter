"""Profile metadata and the patch context shared by every radio."""
import struct
from dataclasses import dataclass

from .arm import branch
from .errors import PatchError

SPOT_PLUGIN_MAGIC = 0x53504F54


@dataclass(frozen=True)
class LoaderAPI:
    """The first 16 bytes of an image-side loader: magic + Thumb entries."""

    path: str
    data: bytes
    init: int
    hid: int
    draw: int


def load_loader(path, label="loader"):
    """Read a loader/plugin binary and validate its ``spot_plugin_api_t``."""
    try:
        with open(path, "rb") as f:
            data = f.read()
    except OSError as exc:
        raise PatchError(f"cannot read {label}: {exc}") from exc

    if len(data) < 16:
        raise PatchError(f"{label} is shorter than its 16-byte API header")
    magic, init, hid, draw = struct.unpack_from("<IIII", data, 0)
    if magic != SPOT_PLUGIN_MAGIC:
        raise PatchError(f"bad {label} magic 0x{magic:08X}")
    if not (init & 1 and hid & 1 and draw & 1):
        raise PatchError(f"{label} API addresses must be Thumb (bit 0 set)")
    return LoaderAPI(path=path, data=data, init=init, hid=hid, draw=draw)


class Profile:
    """Per-radio patch description.

    Subclasses provide the model constants and a small ``apply`` method.  The
    patch pipeline in :mod:`display_patch.patcher` owns validation, encoding,
    record/CRC writing and reporting for every model.
    """

    model = ""
    display_name = ""
    display_version = ""
    record_type = "PC"
    stock_name = ""
    output_name = ""
    loader_label = "loader"

    base = 0x20100000
    tramp_vma = 0
    loader_vma = 0
    hole_end = 0

    # Loader symbols the full feature set needs (documentation/validation).
    required_symbols = ()
    optional_symbols = ()

    # CLI features this profile understands.
    supports = frozenset()

    @classmethod
    def validate_options(cls, args):
        """Reject model-specific options the profile does not implement."""
        for feature, option in (
            ("touch", "touch_entry"),
            ("encoder", "enc_entry"),
            ("init", "init_hook"),
            ("menu", "menu_draw"),
            ("led", "led_entry"),
            ("key", "key_entry"),
            ("waterfall", "waterfall"),
            ("ring", "ring"),
            ("hook-only", "hook_only"),
            ("wf-noop", "wf_noop"),
        ):
            value = getattr(args, option, None)
            if value and feature not in cls.supports:
                raise PatchError(
                    f"--{option.replace('_', '-')} is not supported for "
                    f"{cls.display_name}")

    def preflight(self, ctx):
        """Check loader placement before any image bytes are changed."""

    def apply(self, ctx):
        """Write trampolines, loader, hooks and model extras."""
        raise NotImplementedError


class PatchContext:
    """Working image plus checked write helpers for a profile."""

    def __init__(self, profile, stock, api, args):
        self.profile = profile
        self.stock = stock
        self.image = stock.image
        self.api = api
        self.args = args
        self.base = profile.base
        self.notes = []
        self.tramp_vma = _option_address(
            args, "tramp_vma", profile.tramp_vma)
        self.loader_vma = _option_address(
            args, "loader_vma", profile.loader_vma)

    # -- option lookup ----------------------------------------------------
    @property
    def force(self):
        return bool(getattr(self.args, "force", False))

    def symbol(self, option):
        """Return a Thumb entry address passed on the command line, or 0."""
        raw = getattr(self.args, option, None)
        if not raw:
            return 0
        try:
            return int(raw, 16)
        except ValueError as exc:
            raise PatchError(
                f"invalid hexadecimal address for "
                f"--{option.replace('_', '-')}: {raw!r}") from exc

    # -- region checks/writes --------------------------------------------
    def check_region(self, vma, size, what):
        off = vma - self.base
        if off < 0 or off + size > len(self.image):
            raise PatchError(f"{what} outside image")
        bad = [i for i in range(size)
               if self.image[off + i] not in (0x00, 0xFF)]
        if bad and not self.force:
            raise PatchError(
                f"{what} at 0x{vma:08X} is not free "
                f"({len(bad)} non-0xFF/0x00 bytes; use --force to override)")

    def put(self, vma, code, what):
        """Check that a region is free, then write ``code`` there."""
        self.check_region(vma, len(code), what)
        off = vma - self.base
        self.image[off:off + len(code)] = code

    def put_unchecked(self, vma, data):
        """Write bytes without a free-space check (fixed state words)."""
        off = vma - self.base
        self.image[off:off + len(data)] = data

    # -- ARM branch patches ----------------------------------------------
    def patch_bl(self, site, target):
        off = site - self.base
        self.image[off:off + 4] = branch("bl", site, target)

    def patch_b(self, site, target):
        off = site - self.base
        self.image[off:off + 4] = branch("b", site, target)

    def patch_stock_bytes(self, vma, old_hex, new_hex, what="patch"):
        """Replace known stock bytes, refusing to touch an unexpected build."""
        old = bytes.fromhex(old_hex)
        new = bytes.fromhex(new_hex)
        off = vma - self.base
        if self.image[off:off + len(old)] != old:
            raise PatchError(
                f"{what} at 0x{vma:08X} does not match stock bytes "
                f"(found {self.image[off:off + len(old)].hex()}, "
                f"expected {old_hex})")
        self.image[off:off + len(new)] = new


def align4(value):
    return (value + 3) & ~3


def _option_address(args, option, default):
    raw = getattr(args, option, None)
    if not raw:
        return default
    try:
        return int(raw, 16)
    except ValueError as exc:
        raise PatchError(
            f"invalid hexadecimal address for "
            f"--{option.replace('_', '-')}: {raw!r}") from exc


__all__ = [
    "LoaderAPI",
    "PatchContext",
    "PatchError",
    "Profile",
    "SPOT_PLUGIN_MAGIC",
    "align4",
    "load_loader",
]
