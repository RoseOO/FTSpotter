"""Registry of supported DISPLAY profiles."""
from .ft710 import Ft710Profile
from .ftdx10 import Ftdx10Profile
from .ftdx101d import Ftdx101dProfile

PROFILES = {
    p.model: p for p in (Ft710Profile, Ftdx10Profile, Ftdx101dProfile)
}


def get_profile(model):
    """Return the profile instance for ``model`` (case-insensitive)."""
    key = model.lower()
    try:
        return PROFILES[key]()
    except KeyError:
        raise KeyError(
            f"unknown model {model!r}; choose one of "
            + ", ".join(sorted(PROFILES))) from None


__all__ = ["PROFILES", "get_profile"]
