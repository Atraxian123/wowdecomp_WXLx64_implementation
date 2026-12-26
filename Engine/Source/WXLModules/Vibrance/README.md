# wxl_vibrance
Colour vibrancy and contrast for the 3D world, tuned live from `[Vibrance]` in `WXL\WXLSetup.ini` (keys in the root README and the
example ini). The interface, chat bubbles and floating names keep their colours.

- `Vibrance` strengthens (or, below 0, mutes) dull colours more than vivid ones. Greys and pure white do not change.
- `Saturation` scales every colour alike; 0 is black and white.
- `Contrast` deepens shadows and lifts highlights (below 0, flattens them). Black and white stay as they are.

It runs after `wxl_bloom`, so the glow is adjusted too. Log lines are tagged `VIBRANCE`. Direct3D 9 / 9Ex only.
