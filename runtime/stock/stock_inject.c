/* xivlegacy-inject32.exe <pid> <dll>: loads a DLL into a 32-bit process the launcher created
 * suspended (the original ffxivgame.exe). It is 32-bit itself, so its kernel32!LoadLibraryW is at
 * the address the game's own kernel32 has. Exit code 0: loaded. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <wchar.h>

int main(void)
{
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc != 3)
    {
        fprintf(stderr, "usage: xivlegacy-inject32 <pid> <dll>\n");
        return 2;
    }
    DWORD pid = (DWORD)wcstoul(argv[1], NULL, 10);
    const wchar_t* dll = argv[2];
    SIZE_T size = (wcslen(dll) + 1) * sizeof(wchar_t);
    HANDLE p = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
                               PROCESS_VM_READ,
        FALSE, pid);
    if (!p)
    {
        fprintf(stderr, "OpenProcess(%lu): error %lu\n", (unsigned long)pid, GetLastError());
        return 1;
    }
    void* mem = VirtualAllocEx(p, NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem || !WriteProcessMemory(p, mem, dll, size, NULL))
    {
        fprintf(stderr, "writing the DLL path: error %lu\n", GetLastError());
        return 1;
    }
    FARPROC load = GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
    HANDLE t = CreateRemoteThread(p, NULL, 0, (LPTHREAD_START_ROUTINE)load, mem, 0, NULL);
    if (!t)
    {
        fprintf(stderr, "CreateRemoteThread: error %lu\n", GetLastError());
        return 1;
    }
    if (WaitForSingleObject(t, 20000) != WAIT_OBJECT_0)
    {
        fprintf(stderr, "LoadLibraryW didn't return within 20 s\n");
        return 1;
    }
    DWORD got = 0;
    GetExitCodeThread(t, &got);
    VirtualFreeEx(p, mem, 0, MEM_RELEASE);
    if (!got)
    {
        fprintf(stderr, "LoadLibraryW failed in the game\n");
        return 1;
    }
    return 0;
}
