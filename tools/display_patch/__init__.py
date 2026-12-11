"""Unified DISPLAY SFL patcher for the FTSpotter / DX-spot overlay.

The package is split into small pieces:

* :mod:`display_patch.sfl` - the shared Yaesu SFL codec and stock-image checks.
* :mod:`display_patch.arm` - Keystone ARM/Thumb helpers used by the profiles.
* :mod:`display_patch.model` - profile metadata and the patch context.
* :mod:`display_patch.profiles` - one profile per radio (FT-710, FTdx10,
  FTDX101D).
* :mod:`display_patch.patcher` - the model-independent patch pipeline.

Adding a radio means adding a profile in ``profiles/`` and registering it in
``profiles/__init__.py``; the patch pipeline does not need to change.
"""

from .errors import PatchError
from .model import Profile
from .patcher import patch_sfl

__all__ = ["PatchError", "Profile", "patch_sfl"]
