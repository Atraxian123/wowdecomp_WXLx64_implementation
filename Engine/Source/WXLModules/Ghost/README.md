# Ghost effects (`wxl_ghost.dll`)

Draws the units that have a **ghost effect** as translucent shells blended over their normal look: the texture as a grayscale tinted in one color, an unlit
sheen on the polygons at the edges of the model (in its own color when the effect has one), and an opacity that rises from the bottom of the model upward. Where the effect is faded (below the ramp,
while it fades in or out, while it hands over to another effect) the unit's normal model shows, so the effect grows out of the model and goes back into it.
When a unit passes from one effect to another (or to the same one again) both are drawn for the length of the new one's fade in, one growing as the other
shrinks, so the unit never goes bare in between. The effects are defined in `WXL\VisualEffectsExtra.csv` and put on
units by the eight `...Effect` columns of `WXL\SpellVisualExtra.csv`: see `Engine/Source/WXLModules/SpellVisualExtra/SpellVisualExtra.md`. This module
draws; it does not decide who has what.

It does nothing, and costs nothing, while no unit has an effect. When one does, the units' models (a mount, its rider and their gear count as one unit) are drawn by
the module instead of by the client, batch by batch.

## Settings (`WXL\WXLSetup.ini`)

```ini
[Ghost]
Enabled=1            ; 0 = the module does not load (needs a restart)
KeepModel=1          ; the default of an effect that leaves the KeepModel column of VisualEffectsExtra.csv empty: 1 = the normal model stays and the effect is blended over it; 0 = the effect replaces the model (what is faded is see-through); 3 = as 1, and the model underneath takes the same alpha and ramp, eased in and out with the effect
BlendModes=1         ; 1 = a batch the client blends is drawn blended the same way (additive stays additive: its black stays see-through); 0 = every batch as alpha-blended
MeshAlpha=1          ; 1 (needs BlendModes=1) = alpha across all the materials of a mesh, and an opaque material's texture alpha ignored; 0 = every batch on its own
DepthPrepass=1       ; 1 = a depth-only pass first, so a batch shows one layer where the model folds over itself (only for the effects that replace the model)
AlphaRef=0.35        ; texture alpha below this is cut out (fur, wings and hair cards)
Brightness=1.0       ; how bright the grayscale texture is before the tint
FlatCurvature=0.3    ; the sheen fades out on surfaces that curve less than this (1 / yards): flags, banners, flat cloth. 0 = every surface gets the sheen
FlatDebug=0          ; 1 = paint the sheen's fade instead of the effect: green = sheen, red = flat, no sheen (to tune FlatCurvature)
FresnelPower=3.0     ; the defaults of an effect of VisualEffectsExtra.csv that leaves its own empty
FresnelIntensity=1.5
Debug=0              ; 1 = log the vertex format, the projection and bone constants of the first ghost batch, and the model height found
```

The ini is read again when it is saved. Everything is logged under `GHOST` (WXL.log is itself opt-in: `[Log] Enabled=1`).

## The sheen and flat surfaces

The sheen (the Fresnel) is stronger where a surface turns away from the viewer. A surface seen from its back counts as turned away exactly as from the front (a
two-sided flag used to turn all white from behind). A surface that is flat, with nothing curving in it, would still turn uniformly bright at a slant, so the sheen
is also scaled by how much the surface curves: the change of its normal per yard, measured across the screen (the pixel shader's derivatives, `ps_2_a`). Below
`FlatCurvature` the sheen fades out, smoothly. A forearm curves at about 10, a body at 2 to 4, a cloak a little, a flag close to 0. Set `FlatDebug=1` to see the
fade, and move `FlatCurvature` until the flags are red and what should shine is green. Without `ps_2_a` the sheen is the plain one (it is logged).

## What it needs, and when it steps aside

* The client must be drawing M2 models with its **vertex shaders** (the shader path of the 3.3.5 client, the default). With the fixed pipeline the module leaves
  every model to the client.
* `d3dcompiler_47.dll` (or `_43`) on the machine: the shaders are compiled when first needed. Without it nothing is drawn by the module.
* A batch is only taken over when its shaders exist; a batch whose vertex format the module cannot build a shader for is drawn by the client as usual.

## Known limits

* The batches of one model are drawn in the client's order: one that is drawn before the one in front of it blends under it. The depth pass keeps one layer
  inside each batch only.
* A batch with several texture layers is drawn once per layer, so it is a little more opaque than the rest.
* **Blend modes.** The module reads how the client is about to blend each batch and draws its layers the same way (`BlendModes=1`). An **additive** batch (a glow, a
  flame, a magic aura on a mesh: the client adds it, so its black adds nothing) is added too: its texture's brightest channel, tinted, goes in with the opacity of the
  effect and its ramp, with no floor, and the sheen is held back where the texture is dark, so what was see-through stays see-through. An **alpha-blended** batch takes its
  texture's alpha as part of the opacity, so soft edges stay soft. Neither is cut out at `AlphaRef`, and neither writes depth in the depth-only pass (what it draws where it
  is see-through must not hide what is behind it). Opaque and alpha-tested batches (most of the body) are as before. A batch the client blends by **multiplying** (shadows and
  decals) is left to the client untouched. `BlendModes=0` is the old behavior: everything alpha-blended, additive meshes included. Set `Debug=1` to see in the log which kind
  of batch the module meets.
* **Meshes with several materials** (`MeshAlpha=1`, needs `BlendModes=1`). A mesh can be drawn by the client several times over the same triangles: an opaque material, an
  additive sheen, an alpha-blended overlay. The module groups the batches of a model that draw the same triangles and judges alpha across all of them, not batch by batch:
  an **opaque** material that the client does not alpha-test is not cut out by its texture's alpha (which often carries a gloss or environment mask, and left holes);
  where an effect **replaces** the model, a later opaque or alpha-blended material of the mesh is drawn only where the earlier opaque one left the pixel uncovered
  (the union of what the materials cover, no stacking, nothing erased); where the effect is blended **over** the client's draw (KeepModel 1 and 3), the later alpha-blended
  material's layer gets the opacity that puts back what the client's draw of it covered, so the shell keeps the effect's opacity where the overlay is opaque
  instead of fading out. The color of the shell is the first opaque material's. An additive material still adds its light. Limits: the first material has to write
  depth (an opaque or alpha-tested one does); batches of a mesh that is split over several different triangle ranges are separate meshes. `MeshAlpha=0` is the old behavior.
* The model's own shadow and the unit outline (`wxl_outline`) are not changed by it.
* The sheen needs normals in the vertex format, and the fade needs the model's bounding box; without them the batch is drawn without the sheen or without the fade.
* The vertex shader repeats what the client's does for M2 models, from the client's source: the bone palette from register `c31` (three registers a bone, up to 75 bones: `c31` to `c255`, so the shader keeps no constants of its own in that range), the
  projection in `c2` to `c5`. If a model comes out wrong (distorted, or in the wrong place), set `Debug=1` and send the `GHOST` lines of `WXL.log`: they
  show the vertex format and the constants the shader read.

## How it fits the client

`Engine/Source/WXL/Sdk` only. Events: `OnM2BatchDrawPre` (the client's device raises it just before it draws a model batch the renderer names; setting `skip` stops that
draw), `OnM2BatchDraw` (the same draw's parameters, with the buffers still bound), `OnEndScene` (who has an effect, for the next frame), `OnDeviceLost`. API members: `ghostStates`,
`ghostSetRendererActive`, `ghostShadersEnabled`, `ghostModelBoundsZ`, and the equip section's `modelInfo` (the parent walk). The state it reads is kept by
`Engine/Source/WXLApi/GhostHost.cpp`. `wxl_d3d9_guard.hpp` saves and restores the device state around each draw.
