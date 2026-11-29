# Controller render models

`crystal_controller_left/` and `crystal_controller_right/` are Pimax's own SteamVR render
models, copied unmodified from a Pimax Play installation at
`SteamVRSupport/drivers/aapvr/resources/rendermodels/`.

Provenance and licence: these are **Pimax's own model files**, copied unmodified. They are not
covered by this repository's GPL-3.0-or-later licence, which covers the source code written for
this driver. No licence grant from Pimax is asserted here; they are redistributed so the hardware
can be used, and the copyright remains Pimax's. See [`ASSETS.md`](../../ASSETS.md) for the full
split. If redistribution ever becomes a problem, delete this directory, point
`Prop_RenderModelName_String` back at `generic_controller`, and the driver still works; only the
visual model is lost.

Each model is a SteamVR rendermodel directory: a `.json` describing components, `.obj`/`.mtl`
meshes and textures. The `tip` component is the one that matters for pose: SteamVR expects the
pose at the origin of the render model, so `qDriverFromHeadRotation` is set from it (see
`ControllerDevice::applyProperties`).
