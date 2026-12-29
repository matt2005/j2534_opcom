// SPDX-License-Identifier: GPL-3.0-only
// The program a J2534 application starts from its adapter's "configure" button (the registry's
// ConfigApplication value). The driver has no settings window; its settings are opcom.ini in the
// common application data folder, so this opens that file in Notepad.
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <string>

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    char folder[MAX_PATH] = "";
    if (SHGetFolderPathA(NULL, CSIDL_COMMON_APPDATA, NULL, SHGFP_TYPE_CURRENT, folder) != S_OK || !*folder) {
        MessageBoxA(NULL, "Cannot find the common application data folder.", "OpCom", MB_ICONERROR);
        return 1;
    }
    std::string file = std::string("\"") + folder + "\\OpCom\\opcom.ini\"";
    // ShellExecute returns a value above 32 when it started the program.
    if (reinterpret_cast<INT_PTR>(ShellExecuteA(NULL, "open", "notepad.exe", file.c_str(), NULL, SW_SHOWNORMAL)) <= 32) {
        MessageBoxA(NULL, "Cannot start Notepad.", "OpCom", MB_ICONERROR);
        return 1;
    }
    return 0;
}
