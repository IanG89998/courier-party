// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>

// The lab: our player in the game's own conversation screen, and the script variables lines and conditions use.
namespace dev
{
    // "closed", or the screen's state, who it's with, the line being said and the options shown with their lines
    std::string TalkState();
    // the click that skips to the next response or to the options
    std::string TalkNext();
    // clicks the option whose line is <info>
    std::string TalkPick(uint32_t info);
    // a quest's or placed reference's script variable: read it, or set it in this game only
    std::string ScriptVariable(const char* args);
}
