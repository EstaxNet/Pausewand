// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The game's code called the way a guess of its layout says: a fault in it (a game updated since) is caught here, not in
// the game's own frame. Header only; for sources that include windows.h without its min and max macros.

#include <windows.h>

#include <type_traits>

namespace xm {

// `call(context)`; false when it faulted. Apart: __try takes no objects to unwind.
inline bool guardedCall(void (*call)(void*), void* context)
{
    __try {
        call(context);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// `work()`; false when it faulted.
template <typename Work>
bool guarded(Work&& work)
{
    return guardedCall([](void* context) { (*static_cast<std::remove_reference_t<Work>*>(context))(); }, &work);
}

} // namespace xm
