#pragma once

#include <windows.h>

namespace mmb::plugin {

class Bridge;

// Modal Win32 configuration dialog (UX surface 2). Returns when the user
// closes it. `parent` may be null.
void ShowConfigDialog(HWND parent, Bridge& bridge);

}  // namespace mmb::plugin
