#pragma once

#include "window.h"

namespace ldd {

// UI Automation, for screen readers. Nothing is loaded until one of them asks, and only what it asks for has
// an object: never one for each row.
LRESULT access_window(Window* window, WPARAM wide, LPARAM low);
LRESULT access_table(Window* window, WPARAM wide, LPARAM low);

void access_focus(Window* window, bool table); // the focus moved
void access_changed(Window* window);           // the table has other rows or columns
void access_announce(Window* window, std::string_view text);
void access_closed(Window* window);

} // namespace ldd
