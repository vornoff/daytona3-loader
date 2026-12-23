/* Starts the launcher window with the bundled Python, without a console. Arguments are passed to core.py (command line use). */
#include <windows.h>
#include <wchar.h>
int WINAPI wWinMain(HINSTANCE i, HINSTANCE p, LPWSTR args, int show)
{
    static WCHAR dir[MAX_PATH * 4], cmd[MAX_PATH * 16]; WCHAR *s; STARTUPINFOW si = { sizeof(si) }; PROCESS_INFORMATION pi; DWORD rc = 1; int cli = args && *args; (void)i; (void)p; (void)show;
    GetModuleFileNameW(NULL, dir, MAX_PATH * 4); if ((s = wcsrchr(dir, L'\\'))) *s = 0;
    wsprintfW(cmd, L"\"%s\\python\\%s\" \"%s\\app\\launcher\\%s\" ", dir, cli ? L"python.exe" : L"pythonw.exe", dir, cli ? L"core.py" : L"gui.py"); if (cli && wcslen(args) < 2000) wcscat(cmd, args);
    if (!CreateProcessW(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) { MessageBoxW(NULL, L"python\\pythonw.exe could not be started. Please unpack the whole ZIP file first.", L"Daytona 3 Loader", MB_ICONERROR); return 1; }
    AllowSetForegroundWindow(pi.dwProcessId); if (cli) { WaitForSingleObject(pi.hProcess, INFINITE); GetExitCodeProcess(pi.hProcess, &rc); } else rc = 0;
    return (int)rc;
}
