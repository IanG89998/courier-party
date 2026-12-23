// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // A model's vertex buffer that DirectX could not make no longer crashes the game (vertex_buffers.cpp)
    void FixVertexBuffers();

#ifdef NVCOOP_LAB
    void LabBufferFix(bool fixed);   // false: as the game does it
    std::string LabBufferFail(bool fail);   // true: DirectX refuses to make any new vertex buffer
    std::string LabBuffers();
#endif
}
