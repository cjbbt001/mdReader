// x64 MinGW: gcc -O2 -municode tools/bench.c -o build/bench.exe -lpsapi -lwinmm
// Build the app with MDREADER_BENCH=1 for --paint. Use a non-empty, local fixture.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

enum { RUNS = 7 };

struct WindowSearch {
    DWORD pid;
    HWND window;
};

static BOOL CALLBACK findWindow(HWND window, LPARAM data) {
    struct WindowSearch* search = (struct WindowSearch*)data;
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != search->pid || !IsWindowVisible(window)) return TRUE;
    wchar_t name[64];
    if (!GetClassNameW(window, name, ARRAYSIZE(name)) ||
        (wcscmp(name, L"MdReaderWindow") && wcscmp(name, L"MdReaderTestWindow"))) return TRUE;
    search->window = window;
    return FALSE;
}

struct Sample {
    double visible, paint, working, privateMiB;
};

static int measure(HDESK desktop, wchar_t* desktopName, const wchar_t* exe,
                   const wchar_t* file, int paint, struct Sample* sample) {
    const wchar_t* mutex = paint ? L"MDReader.Test.SingleInstance" : L"MDReader.SingleInstance";
    HANDLE running = OpenMutexW(SYNCHRONIZE, FALSE, mutex);
    if (running || GetLastError() != ERROR_FILE_NOT_FOUND) {
        if (running) CloseHandle(running);
        fputs("MdReader instance already active or inaccessible. Aborting benchmark.\n", stderr);
        return 0;
    }
    wchar_t command[32768];
    if (swprintf(command, ARRAYSIZE(command), L"\"%ls\" \"%ls\"", exe, file) < 0)
        return 0;

    STARTUPINFOW startup = {0};
    startup.cb = sizeof startup;
    startup.lpDesktop = desktopName;
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_SHOWNOACTIVATE;
    PROCESS_INFORMATION child;
    LARGE_INTEGER frequency, start, visible;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    if (!CreateProcessW(exe, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &child)) {
        fprintf(stderr, "CreateProcess failed (%lu)\n", GetLastError());
        return 0;
    }

    int ok = 0;
    const ULONGLONG deadline = GetTickCount64() + 5000;
    struct WindowSearch search = {child.dwProcessId, NULL};
    do {
        EnumDesktopWindows(desktop, findWindow, (LPARAM)&search);
        if (search.window) break;
    } while (GetTickCount64() < deadline && WaitForSingleObject(child.hProcess, 1) == WAIT_TIMEOUT);
    QueryPerformanceCounter(&visible);
    if (!search.window) {
        fputs("Could not find the launched MdReader window.\n", stderr);
        goto finish;
    }
    sample->visible = (visible.QuadPart - start.QuadPart) * 1000.0 / frequency.QuadPart;
    if (paint) {
        LONGLONG first;
        do {
            first = (LONGLONG)(UINT_PTR)GetPropW(search.window, L"MdReader.BenchFirstPaintQpc");
            if (first) break;
        } while (GetTickCount64() < deadline && WaitForSingleObject(child.hProcess, 1) == WAIT_TIMEOUT);
        if (first <= start.QuadPart) {
            fputs("Missing first paint. Check the MDREADER_BENCH build and fixture.\n", stderr);
            goto finish;
        }
        sample->paint = (first - start.QuadPart) * 1000.0 / frequency.QuadPart;
    }

    // Give initial document/image layout time to settle before sampling memory.
    Sleep(1000);
    PROCESS_MEMORY_COUNTERS_EX memory = {0};
    memory.cb = sizeof memory;
    if (WaitForSingleObject(child.hProcess, 0) != WAIT_TIMEOUT ||
        !GetProcessMemoryInfo(child.hProcess, (PROCESS_MEMORY_COUNTERS*)&memory, sizeof memory)) {
        fputs("Process exited or memory sample failed.\n", stderr);
        goto finish;
    }
    sample->working = memory.WorkingSetSize / 1048576.0;
    sample->privateMiB = memory.PrivateUsage / 1048576.0;
    ok = 1;

finish:
    // Only terminate this benchmark's child. WM_CLOSE would persist the fixture.
    if (WaitForSingleObject(child.hProcess, 0) == WAIT_TIMEOUT) {
        TerminateProcess(child.hProcess, 0);
        if (WaitForSingleObject(child.hProcess, 3000) != WAIT_OBJECT_0) ok = 0;
    }
    CloseHandle(child.hProcess);
    CloseHandle(child.hThread);
    return ok;
}

static int compare(const void* lhs, const void* rhs) {
    double a = *(const double*)lhs, b = *(const double*)rhs;
    return (a > b) - (a < b);
}

static double median(double* data) {
    qsort(data, RUNS, sizeof(*data), compare);
    return data[RUNS / 2];
}

int wmain(int argc, wchar_t** argv) {
    int paint = argc == 4 && !wcscmp(argv[3], L"--paint");
    if (argc != 3 && !paint) {
        fputs("usage: bench <exe> <test Markdown file> [--paint]\n", stderr);
        return 1;
    }
    wchar_t file[32768];
    DWORD length = GetFullPathNameW(argv[2], ARRAYSIZE(file), file, NULL);
    if (!length || length >= ARRAYSIZE(file) || (GetFileAttributesW(file) & FILE_ATTRIBUTE_DIRECTORY)) {
        fputs("Missing or invalid test file.\n", stderr);
        return 1;
    }

    // Keep real visible-window semantics without flashing windows on the user's desktop.
    wchar_t name[64];
    swprintf(name, ARRAYSIZE(name), L"MdReaderBench-%lu", GetCurrentProcessId());
    HDESK desktop = CreateDesktopW(name, NULL, NULL, 0, GENERIC_ALL, NULL);
    if (!desktop) {
        fprintf(stderr, "CreateDesktop failed (%lu)\n", GetLastError());
        return 1;
    }
    double visible[RUNS], first[RUNS], working[RUNS], privateMiB[RUNS];
    int fineTimer = timeBeginPeriod(1) == TIMERR_NOERROR;
    int i;
    for (i = 0; i < RUNS; ++i) {
        struct Sample s = {0};
        if (!measure(desktop, name, argv[1], file, paint, &s)) break;
        visible[i] = s.visible;
        first[i] = s.paint;
        working[i] = s.working;
        privateMiB[i] = s.privateMiB;
        printf("%d: %.1f ms visible", i + 1, s.visible);
        if (paint) printf(", %.1f ms first paint", s.paint);
        printf(", %.1f MiB working set, %.1f MiB private\n", s.working, s.privateMiB);
    }
    if (fineTimer) timeEndPeriod(1);
    CloseDesktop(desktop);
    if (i != RUNS) return 1;
    printf("Median (%d): %.1f ms visible", RUNS, median(visible));
    if (paint) printf(", %.1f ms first paint", median(first));
    printf(", %.1f MiB working set, %.1f MiB private\n", median(working), median(privateMiB));
    return 0;
}
