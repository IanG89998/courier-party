// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

namespace coop
{
    constexpr int kHealthBarWidth = 100;
    constexpr float kHealthBarLow = 0.25f;   // below this the bar is red

    struct HealthBar
    {
        bool show = false;
        int fill = 0;   // of kHealthBarWidth
        bool low = false;
        bool operator==(const HealthBar&) const = default;
    };

    // Nothing until the player's health is known, and nothing while they're down: the DOWNED marker says that.
    inline HealthBar HealthBarFor(float health, float maxHealth)
    {
        if (!(maxHealth > 0) || !(health > 0))
            return {};
        float part = health < maxHealth ? health / maxHealth : 1.0f;
        int fill = static_cast<int>(part * kHealthBarWidth + 0.5f);
        return {true, fill < 1 ? 1 : fill, part < kHealthBarLow};
    }
}
