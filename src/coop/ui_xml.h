// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace coop
{
    // The game squeezes every menu XML before parsing it (Menu::LoadCompressedXML, 0x00A1CE70): it allocates a buffer
    // the size of the text, copies the text in without tabs, line breaks, comments and extra spaces, then writes a
    // closing zero after the last byte copied. When nothing is squeezed out, that zero lands one byte past the buffer.
    // The heap rounds sizes up to 4, so this only bites when the length is a multiple of 4: the zero then clears the
    // low byte of the next heap block's header, and a later free walks into the wrong block and crashes
    // (FalloutNV.exe+6AA60A). Our HUD XML (InjectUIComponent) has nothing to squeeze, and the feed's 304-byte lines
    // hit this.

    // Line breaks are always dropped by the squeeze, so ending with one leaves room for the zero. A second one keeps
    // the length off a multiple of 4 as well, in case a line break is ever kept.
    inline std::string SafeUiXml(std::string_view xml)
    {
        std::string out(xml);
        out += '\n';
        if (out.size() % 4 == 0)
            out += '\n';
        return out;
    }

    // How many bytes the game's squeeze writes before its closing zero (the zero goes at this index). Same steps as
    // the game's loop, for tests: this must be less than the text's length or the zero overflows.
    inline size_t SqueezedXmlLength(std::string_view xml)
    {
        size_t lineLength = 0;
        bool newline = false;
        bool newlineNow = false;
        bool comment = false;
        long pos = 0;
        char c1 = 0, c2 = 0, c3 = 0;
        for (size_t a = 0; a < xml.size() && xml[a]; ++a)
        {
            const char ch = xml[a];
            if (ch == '\t' || ch == '\n' || ch == '\r')
                continue;
            if (comment)
            {
                if (c2 == '-' && c1 == '-' && ch == '>')
                    comment = false;
                c3 = c2;
                c2 = c1;
                c1 = ch;
                continue;
            }
            if (ch == ' ')
            {
                if (c1 == ' ' || c1 == '>')
                    continue;
            }
            else if (c1 == ' ' && (ch == '<' || ch == '>'))
                --pos;
            else if (c2 == ' ' && c1 == '/' && ch == '>')
                --pos;
            else if (c3 == '<' && c2 == '!' && c1 == '-' && ch == '-')
            {
                c3 = c2 = c1 = 0;
                pos -= 3;
                comment = true;
                continue;
            }
            if (lineLength > 100000)
            {
                if (newline && ch == '>')
                    newlineNow = true;
                else if (c1 == '<' && ch == '/')
                    newline = true;
            }
            ++pos;
            c3 = c2;
            c2 = c1;
            c1 = ch;
            ++lineLength;
            if (newlineNow)
            {
                newline = false;
                newlineNow = false;
                ++pos;
                lineLength = 0;
            }
        }
        return pos < 0 ? 0 : static_cast<size_t>(pos);
    }
}
