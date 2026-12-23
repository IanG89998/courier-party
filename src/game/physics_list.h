// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    void FixPhysicsList();
#ifdef NVCOOP_LAB
    // For a look at the list from outside the game's own code: waits as a ray does
    struct PhysicsListRead
    {
        PhysicsListRead();
        ~PhysicsListRead();
        bool held;
    };
    void LabPhysicsListLock(bool fixed);   // false: as the game does it
    std::string LabPhysicsList();
    std::string LabPhysicsWaits();   // how long rays and changes waited, by thread
#endif
}
