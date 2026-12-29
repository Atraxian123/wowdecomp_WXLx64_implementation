// WXL: names the M2 model of the WMO doodad under the cursor in the chat frame.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Event.h)
//
// For finding which model file a piece of a building is made of (a doodad that renders distorted, a wrong texture, a
// misplaced prop): with the toggle on, resting the cursor over a doodad that belongs to a WMO puts one system message in the
// chat frame, "[WMO doodad] <model path>", once each time the cursor lands on another doodad. Doodads of the terrain, units
// and game objects are not named. The doodad is found the way the client finds what a click would hit: the cursor's line is
// cast through the WMO placements, so a doodad behind a wall or hidden by another is not reported, and only doodads that are
// being drawn (not culled) are tested.
//
//     [WMO Doodad Hover]
//     WMODoodadHover=0     ; 1 = name the WMO doodad under the cursor in the chat frame (default 0)
//     IntervalMs=100       ; how often the cursor is tested (a test casts one line through the nearby WMOs)
//     FullPath=1           ; 1 = the model's path in the archive, 0 = the file name only
//     ShowWmo=0            ; 1 = add the WMO file and group the doodad is in
//     AllModels=0          ; 1 = name any .m2 under the cursor, not only WMO doodads: the doodads of the terrain ("[doodad]"), game objects
//                          ;     ("[object]"), and every other drawn model ("[model]", "[attached model]"): units, players, items, effects
#pragma once

class CGWorldFrame;

namespace wxl::doodadhover
{
    /// True when [WMO Doodad Hover] WMODoodadHover=1.
    bool Enabled();

    /// Called once per frame by CGWorldFrame::Update, with the player in the world. Does nothing (one ini read) while off.
    void Update(CGWorldFrame* frame);
}
