/* Thermic64.exe: the program Windows players and RecompLauncher start. It runs
 * the launcher script with the Python shipped in tools\python.
 * With --prepare or --play it stays silent and passes its output on; started by
 * hand without them it opens a console that shows the progress. */
#include <windows.h>
#include <stdio.h>
#include <wchar.h>

static wchar_t command[32768];

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR arguments, int show) {
    wchar_t folder[4096];
    DWORD length = GetModuleFileNameW(NULL, folder, 4096);
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION child;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = { 0 };
    HANDLE job;
    DWORD flags, code = 1;
    BOOL silent, inherit = FALSE;
    wchar_t* slash;
    (void)instance; (void)previous; (void)show;

    if (length == 0 || length >= 4096) return 1;
    slash = wcsrchr(folder, L'\\');
    if (slash != NULL) *slash = L'\0';
    if (_snwprintf_s(command, 32768, _TRUNCATE,
                     L"\"%s\\tools\\python\\python.exe\" -X utf8 -E -s \"%s\\Thermic64\" %s",
                     folder, folder, arguments) < 0) return 1;

    silent = wcsstr(arguments, L"--prepare") != NULL || wcsstr(arguments, L"--play") != NULL
          || wcsstr(arguments, L"--version-info") != NULL;
    if (silent) {
        flags = CREATE_NO_WINDOW;
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        inherit = TRUE;
    } else {
        flags = CREATE_NEW_CONSOLE;
    }

    /* Stopping this program also stops the build or the game. */
    job = CreateJobObjectW(NULL, NULL);
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));

    if (!CreateProcessW(NULL, command, NULL, NULL, inherit, flags | CREATE_SUSPENDED,
                        NULL, NULL, &startup, &child)) {
        MessageBoxW(NULL, L"tools\\python\\python.exe could not be started. Unpack the whole zip.",
                    L"Thermic64", MB_ICONERROR);
        return 1;
    }
    AssignProcessToJobObject(job, child.hProcess);
    ResumeThread(child.hThread);
    WaitForSingleObject(child.hProcess, INFINITE);
    GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    CloseHandle(job);
    return (int)code;
}
