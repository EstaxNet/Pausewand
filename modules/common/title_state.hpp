#pragma once

// Whether the game is at its title screen (no game played), told to the menu when it changes: the menu shows
// Pausewand's logo meanwhile (PwHost::atTitle, SDK 1.6). One per player module, on its own thread. Header only.

#include <pausewand.h>

namespace xm::modules {

class TitleState {
public:
    // The state now; the menu is told only when it differs from the last one told (and never by an older menu).
    void tell(const PwHost* host, bool atTitle)
    {
        const int now = atTitle ? 1 : 0;
        if (now == told_ || !PW_HAS(host, atTitle))
            return;
        told_ = now;
        host->atTitle(atTitle);
    }

private:
    int told_ = -1; // nothing told yet
};

} // namespace xm::modules
