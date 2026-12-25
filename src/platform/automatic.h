#pragma once

namespace ldd {

// Compares two files without a window. Returns the exit code of the program:
// 0 equal, 1 different, 2 error, 3 no differences but not everything was compared.
int run_automatic(int count, wchar_t** arguments);

bool wants_automatic(int count, wchar_t** arguments);

} // namespace ldd
