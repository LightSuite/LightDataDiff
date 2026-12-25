#include <windows.h>
#include <shellapi.h>

#include "platform/automatic.h"
#include "ui/window.h"

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    int count = 0;
    wchar_t** const arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!arguments)
        return 2;
    if (ldd::wants_automatic(count, arguments))
        return ldd::run_automatic(count, arguments);

    static ldd::Window window;
    // Without waiting for a thread that may be in the middle of a slow read.
    ExitProcess(static_cast<UINT>(window.run(instance, count, arguments)));
}
