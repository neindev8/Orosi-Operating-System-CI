/*
 * Test for wmic process call command
 * Tests that wmic process call terminate works
 */

#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <windows.h>

int wmain(int argc, wchar_t *argv[])
{
    wchar_t cmd[1024];
    FILE *fp;
    int ret;

    /* Test 1: Try calling a WMI method (terminate on nonexistent process) */
    wcscpy(cmd, L"wmic process where \"name='nonexistent.exe'\" call terminate");

    fp = _wpopen(cmd, L"r");
    if (!fp) {
        wprintf(L"Failed to run wmic command\n");
        return 1;
    }

    wchar_t line[1024];
    int found_error = 0;
    int found_success = 0;

    while (fgetws(line, sizeof(line)/sizeof(wchar_t), fp)) {
        wprintf(L"%s", line);
        if (wcsstr(line, L"Command not supported")) {
            found_error = 1;
        }
        if (wcsstr(line, L"succeeded")) {
            found_success = 1;
        }
    }

    ret = _pclose(fp);

    if (found_error) {
        wprintf(L"TEST FAILED: wmic call verb returned 'Command not supported'\n");
        return 1;
    }

    if (!found_success) {
        wprintf(L"TEST PASSED: wmic call verb did not error (nonexistent process expected)\n");
        return 0;
    }

    wprintf(L"TEST PASSED: wmic call verb succeeded\n");
    return 0;
}
