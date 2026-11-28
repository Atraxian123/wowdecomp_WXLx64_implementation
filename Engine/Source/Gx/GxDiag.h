#pragma once

// Small bridge between the Gx device and the code that issues unusual draws (the shader 23 single pass).
// Header only, so every translation unit shares the one flag.

namespace wxl::gx
{
    // Set by the device's vertex pointer sync when D3D9 refused to create the vertex declaration of the current vertex layout
    // (the draw is then skipped: drawing without a declaration crashes inside d3d9). Recomputed on every draw.
    inline bool& VertexDeclRejectedFlag()
    {
        static bool s_flag = false;
        return s_flag;
    }

    inline bool VertexDeclRejected()
    {
        return VertexDeclRejectedFlag();
    }

    inline void SetVertexDeclRejected(bool rejected)
    {
        VertexDeclRejectedFlag() = rejected;
    }
}
