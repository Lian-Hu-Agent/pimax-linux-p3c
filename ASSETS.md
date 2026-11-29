# Assets and licensing

The licence in [`LICENSE`](LICENSE) is **GPL-3.0-or-later** and covers the source code written for
this driver: everything under `src/`, `tools/`, `scripts/`, the build files, and the documentation.

Not every file in the repository is ours, and the GPL header on the source does not silently extend
to them:

| asset | where | status |
|---|---|---|
| Driver, probe, guide and panel source | `src/`, `tools/*.cpp`, `tools/*.h` | ours, GPL-3.0-or-later |
| Configuration | `config/pimax.json` | ours, GPL-3.0-or-later |
| Guide artwork | `resources/guide/*.svg` | ours, GPL-3.0-or-later |
| Device and status icons | `resources/*.svg`, `resources/*.png` | ours, GPL-3.0-or-later |
| Controller render models | `resources/rendermodels/crystal_controller_*` | **Pimax's**, copied unmodified from a Pimax Play installation; not covered by our licence |
| nlohmann/json (submodule, v3.12.0) | `third_party/nlohmann` | MIT, licence in the submodule; used for the config and input-profile readers |
| OpenVR headers (submodule, v2.15.6) | `third_party/openvr` | BSD-3-Clause, licence in the submodule; only `headers/openvr_driver.h` is compiled against, and it is not redistributed in the release tarball |
| Reverse-engineered constants and tables | `docs/`, `config/` | facts and measurements; the prose and the files are ours |

The render models are the only redistributed Pimax files. They are needed for the controllers to
appear as the hardware they are, and they can be removed: deleting
`resources/rendermodels/crystal_controller_*` and pointing the controller's render-model property at
`generic_controller` leaves every functional part of the driver working.

If you redistribute this repository, keep this file and the render-model README with it. If you
have a commercial licence for the code, that licence does not automatically cover Pimax's models.
