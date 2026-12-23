#pragma once

#include <string>

namespace game
{
    void GuardBodySwaps();   // a model isn't copied while the game puts it in the world and changes its physics body
#ifdef NVCOOP_LAB
    void LabBodySwapGuard(bool on);
    void LabBodySwapSlow(int ms);   // the first copy of each model whose body can be swapped takes this much longer
    std::string LabBodySwaps();
#endif
}
