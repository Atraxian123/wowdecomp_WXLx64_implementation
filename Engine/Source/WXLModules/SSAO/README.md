# wxl_ssao

Ambient occlusion for the 3D world, tuned live from `[AmbientOcclusion]` in `WXL\WXLSetup.ini`. Direct3D 9 / 9Ex, shader
model 3.

## Where it runs
On `OnWorldOpaqueDone`, raised after the opaque world is drawn and before water, particles, spell effects and the interface.
It is raised before the modern water's capture, so water refracts the shaded ground.

## Depth
The client's depth buffer is not replaced. It is copied to a readable texture with the driver's RESZ resolve (AMD, Intel,
DXVK) or NVAPI (NVIDIA), both of which also resolve MSAA; where the bound depth already is readable it is used directly.

## Tuning
`Debug=1` shows the occlusion alone (water and effects still draw over it). Set `Radius` first (size of the shading, in
yards), then `Intensity`. Raise `Bias` if flat ground shows grain or banding. `HalfResolution=1` and fewer `Samples` are the
ways to gain frame rate.

## Troubleshooting
With `[Log] Enabled=1`, `WXL.log` has lines tagged `SSAO`, including `depth: RESZ copy`, `NVAPI copy`, `bound INTZ depth` or
`none` (the card offers no way to read depth, so nothing is drawn).
