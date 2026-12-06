/* clang-cl.exe, lld-link.exe and llvm-lib.exe of the Windows release: each
 * runs the copy of that tool inside Zig, which the release ships anyway for
 * the MIPS patches. Lies in tools\llvm\bin, Zig in tools\zig. */
#include <windows.h>
#include <stdio.h>
#include <wchar.h>

#define SIZE 65536
static wchar_t command[SIZE];

int wmain(void) {
    wchar_t tools[4096], *name, *slash, *rest = GetCommandLineW();
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION child;
    DWORD length = GetModuleFileNameW(NULL, tools, 4096), code = 1;
    int written, level;

    if (length == 0 || length >= 4096) return 1;
    slash = wcsrchr(tools, L'\\');
    if (slash == NULL) return 1;
    name = slash + 1;
    *slash = L'\0';                                    /* ...\tools\llvm\bin */
    for (level = 0; level < 2; level++) {              /* ...\tools */
        slash = wcsrchr(tools, L'\\');
        if (slash == NULL) return 1;
        *slash = L'\0';
    }
    /* Everything after the program name goes on unchanged. */
    if (*rest == L'"') {
        rest = wcschr(rest + 1, L'"');
        rest = rest != NULL ? rest + 1 : L"";
    } else {
        while (*rest && *rest != L' ' && *rest != L'\t') rest++;
    }
    if (_wcsicmp(name, L"clang-cl.exe") == 0)
        written = _snwprintf_s(command, SIZE, _TRUNCATE,
            L"\"%s\\zig\\zig.exe\" clang --driver-mode=cl -resource-dir \"%s\\zig\\lib\" %s",
            tools, tools, rest);
    else
        written = _snwprintf_s(command, SIZE, _TRUNCATE, L"\"%s\\zig\\zig.exe\" %s %s", tools,
            _wcsicmp(name, L"lld-link.exe") == 0 ? L"lld-link" : L"lib", rest);
    if (written < 0) {
        fwprintf(stderr, L"%s: command line too long\n", name);
        return 1;
    }
    if (!CreateProcessW(NULL, command, NULL, NULL, TRUE, 0, NULL, NULL, &startup, &child)) {
        fwprintf(stderr, L"%s: zig.exe could not be started (error %lu)\n", name, GetLastError());
        return 1;
    }
    WaitForSingleObject(child.hProcess, INFINITE);
    GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    return (int)code;
}
