"""ARM/Thumb assembly helpers for the DISPLAY patch trampolines."""
try:
    from keystone import Ks, KS_ARCH_ARM, KS_MODE_ARM
except ImportError as exc:  # pragma: no cover - dependency error path
    raise ImportError(
        "keystone-engine is required (pip install keystone-engine)") from exc

from .errors import PatchError

_KS = Ks(KS_ARCH_ARM, KS_MODE_ARM)


def asm(src, addr):
    """Assemble ARM code at ``addr`` and return the encoded bytes."""
    try:
        encoded, _ = _KS.asm(src, addr)
    except Exception as exc:  # keystone raises its own exception type
        raise PatchError(f"assembly failed at 0x{addr:08X}: {src}: {exc}") from exc
    if encoded is None:
        raise PatchError(f"assembly failed at 0x{addr:08X}: {src}")
    return bytes(encoded)


def branch(kind, site, target):
    """Assemble a single ARM ``bl`` or ``b`` instruction at ``site``."""
    code = asm(f"{kind} #{target:#x}", site)
    if len(code) != 4:
        raise PatchError(f"{kind.upper()} did not assemble to 4 bytes")
    return code


def mov32(reg, value):
    """Return ``movw``/``movt`` source that loads a 32-bit value into ``reg``."""
    return (f"movw {reg}, #{value & 0xFFFF:#x}; "
            f"movt {reg}, #{(value >> 16) & 0xFFFF:#x}")
