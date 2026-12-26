# wxl_bloom

Bloom for the 3D world, tuned live from `[Bloom]` in `WXL\WXLSetup.ini` (keys in the root README and the example ini).

## Where it runs
`CGWorldFrame::OnWorldRender` raises `OnWorldRenderEnd` (`WXLApi/PostFxHost.cpp`) after the world, particles and glares are
drawn and before floating names, chat bubbles and the interface. The client's own full-screen effects (`ffxGlow`, death)
run later and therefore apply on top of the bloom. The login and character screens have none.

## Tuning
Set `Debug=1` to see the glow alone, move `Threshold` until only the things that should shine are left, set `Debug=0`, then
set `Intensity` and `Radius`. The frame is 8 bit, so "brighter than white" does not exist: snow and a bright sky pass the
threshold as readily as a fire does.

`UpperThreshold` keeps those whites in check: a white or pale pixel brighter than it glows only as much as a pixel at that
value. Strongly coloured pixels are not limited. Lower it if snow is still too strong; 1 turns the limit off. At or below
`Threshold`, whites barely glow or not at all.

## Troubleshooting
With `[Log] Enabled=1`, `WXL.log` has lines tagged `BLOOM`: the settings read, the render targets made, and why the pass
is off (no `d3dcompiler_47.dll` / `_43.dll`, targets refused). Nothing at all usually means the DLL is missing from
`WXL\Modules\`, `[Modules] Enabled=0`, or the client runs on OpenGL or Vulkan.
