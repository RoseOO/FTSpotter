# tools

| Folder | Contents |
|---|---|
| `build/` | `install_toolchain.ps1` and the shared `common.ps1` used by the radio build scripts |
| `patcher/` | unified DISPLAY patcher (`patch_display.py`), `display_patch/` profiles, the SFL codec and `export_web_patches.py` |
| `bandplans/` | band-plan CSV data and the generators (`gen_bandplans.py`, `parse_rsgb_bandplan.py`) |
| `dev/` | developer helpers (`spot_layout.py` preview/tests, `test_clusters.py`) |

Typical commands (from the repository root):

```powershell
powershell -ExecutionPolicy Bypass -File tools\build\install_toolchain.ps1
python tools\patcher\patch_display.py --help
python tools\bandplans\gen_bandplans.py
```

The radio build scripts are the normal entry point; they call the patcher for
you. Nothing under `tools/` writes outside the repository.
