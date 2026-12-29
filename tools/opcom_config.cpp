// SPDX-License-Identifier: GPL-3.0-only
// The program a J2534 application starts from its adapter's "configure" button (the registry's
// ConfigApplication value). It chooses how the driver reaches the OP-COM cable (Transport, COM and D2xxSerial in
// opcom.ini, in the common application data folder). The other settings are edited in Notepad from the same window.
// The file is changed only in those three keys; the comments and the other settings are kept.
#include "opcom_ini.h"
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <string>

namespace {

enum {
    ID_TRANSPORT_WINUSB = 101,
    ID_TRANSPORT_D2XX,
    ID_TRANSPORT_COM,
    ID_COM_PORT = 110,
    ID_SERIAL,
    ID_STATUS = 115,
    ID_SAVE = 120,
    ID_NOTEPAD,
    ID_CANCEL,
};

// The transports this window offers, in the order of the radio buttons. WinUSB is the default.
const char *const TRANSPORT_WINUSB = "winusb";
const char *const TRANSPORT_D2XX = "d2xx";
const char *const TRANSPORT_COM = "com";

HWND gComPort = NULL;
HWND gSerial = NULL;
HWND gStatus = NULL;
std::string gPath;
std::string gText;
// Set by "--config <file>" on the command line, so the window can be tested on a copy of opcom.ini.
std::string gConfigOverride;

std::string iniPath() {
    if (!gConfigOverride.empty()) {
        return gConfigOverride;
    }
    char folder[MAX_PATH] = "";
    if (SHGetFolderPathA(NULL, CSIDL_COMMON_APPDATA, NULL, SHGFP_TYPE_CURRENT, folder) != S_OK || !*folder) {
        return "";
    }
    return std::string(folder) + "\\OpCom\\opcom.ini";
}

// Reads the whole file into text. A missing file, or one that cannot be read, gives empty text and false. The
// Win32 calls keep the program's imports to the ones the x64 policy allows.
bool readFile(const std::string &path, std::string &text) {
    text.clear();
    HANDLE file = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                              NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    char buffer[4096];
    for (;;) {
        DWORD count = 0;
        if (!ReadFile(file, buffer, sizeof(buffer), &count, NULL)) {
            CloseHandle(file);
            text.clear();
            return false;
        }
        if (count == 0) {
            break;
        }
        text.append(buffer, count);
    }
    CloseHandle(file);
    return true;
}

// Replaces the file with text. False when the file cannot be created or any byte is not written.
bool writeFile(const std::string &path, const std::string &text) {
    HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, NULL) != FALSE;
    CloseHandle(file);
    return ok && written == text.size();
}

std::string textOf(HWND control) {
    char buffer[256] = "";
    GetWindowTextA(control, buffer, sizeof(buffer));
    std::string text = buffer;
    size_t first = text.find_first_not_of(" \t");
    if (first == std::string::npos) {
        return "";
    }
    return text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

// Plain ASCII tests. The C runtime's ctype functions are not on the x64 import policy.
bool isDigit(char c) {
    return c >= '0' && c <= '9';
}

bool isLetterOrDigit(char c) {
    return isDigit(c) || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

// COM followed by digits, as the driver's COM setting takes it.
bool validComPort(const std::string &port) {
    if (port.size() < 4 || port.compare(0, 3, "COM") != 0) {
        return false;
    }
    for (size_t i = 3; i < port.size(); ++i) {
        if (!isDigit(port[i])) {
            return false;
        }
    }
    return true;
}

// The FTDI serial number: letters and digits, at most 32 of them.
bool validSerial(const std::string &serial) {
    if (serial.size() > 32) {
        return false;
    }
    for (size_t i = 0; i < serial.size(); ++i) {
        if (!isLetterOrDigit(serial[i])) {
            return false;
        }
    }
    return true;
}

int radioFor(const std::string &transport) {
    if (transport == TRANSPORT_D2XX) {
        return ID_TRANSPORT_D2XX;
    }
    if (transport == TRANSPORT_COM) {
        return ID_TRANSPORT_COM;
    }
    return ID_TRANSPORT_WINUSB;
}

std::string transportFor(int radio) {
    if (radio == ID_TRANSPORT_D2XX) {
        return TRANSPORT_D2XX;
    }
    if (radio == ID_TRANSPORT_COM) {
        return TRANSPORT_COM;
    }
    return TRANSPORT_WINUSB;
}

std::string selectedTransport(HWND window) {
    for (int radio = ID_TRANSPORT_WINUSB; radio <= ID_TRANSPORT_COM; ++radio) {
        if (IsDlgButtonChecked(window, radio) == BST_CHECKED) {
            return transportFor(radio);
        }
    }
    return TRANSPORT_WINUSB;
}

void setStatus(const std::string &text) {
    SetWindowTextA(gStatus, text.c_str());
}

// Shows what the file holds now. A transport the window does not offer (tcp, for the simulator) is named, because
// saving replaces it.
void showCurrent(bool existed, const std::string &transport) {
    if (!existed) {
        setStatus("No opcom.ini yet. Save creates it.");
    } else if (transport != TRANSPORT_WINUSB && transport != TRANSPORT_D2XX && transport != TRANSPORT_COM) {
        setStatus("This file uses Transport=" + transport + " (the simulator). Save replaces it.");
    } else {
        setStatus("Current transport: " + transport + ".");
    }
}

void loadSettings(HWND window) {
    gPath = iniPath();
    bool existed = !gPath.empty() && readFile(gPath, gText);
    std::string transport = iniValue(gText, "device", "Transport", TRANSPORT_WINUSB);
    CheckRadioButton(window, ID_TRANSPORT_WINUSB, ID_TRANSPORT_COM, radioFor(transport));
    SetWindowTextA(gComPort, iniValue(gText, "device", "COM", "COM3").c_str());
    SetWindowTextA(gSerial, iniValue(gText, "device", "D2xxSerial", "").c_str());
    if (gPath.empty()) {
        setStatus("Cannot find the common application data folder.");
        return;
    }
    showCurrent(existed, transport);
}

void save(HWND window) {
    std::string transport = selectedTransport(window);
    std::string comPort = textOf(gComPort);
    std::string serial = textOf(gSerial);
    if (transport == TRANSPORT_COM && !validComPort(comPort)) {
        MessageBoxA(window, "Enter the COM port as COM followed by a number, for example COM3.", "OpCom",
                    MB_ICONWARNING);
        return;
    }
    if (!comPort.empty() && !validComPort(comPort)) {
        MessageBoxA(window, "The COM port must be COM followed by a number, for example COM3.", "OpCom",
                    MB_ICONWARNING);
        return;
    }
    if (!validSerial(serial)) {
        MessageBoxA(window, "The cable serial holds letters and digits only, up to 32 characters.", "OpCom",
                    MB_ICONWARNING);
        return;
    }
    std::string updated = setIniValue(gText, "device", "Transport", transport);
    if (!comPort.empty()) {
        updated = setIniValue(updated, "device", "COM", comPort);
    }
    updated = setIniValue(updated, "device", "D2xxSerial", serial);

    if (!writeFile(gPath, updated)) {
        MessageBoxA(window,
                    ("Cannot write " + gPath +
                     ". Check that the OpCom folder exists and that this user can change it.").c_str(),
                    "OpCom", MB_ICONERROR);
        return;
    }
    gText = updated;
    showCurrent(true, transport);
    MessageBoxA(window, "Saved. The driver reads the file when an application next opens the cable.", "OpCom",
                MB_ICONINFORMATION);
}

void openNotepad(HWND window) {
    if (gPath.empty()) {
        MessageBoxA(window, "Cannot find the common application data folder.", "OpCom", MB_ICONERROR);
        return;
    }
    std::string file = "\"" + gPath + "\"";
    // ShellExecute returns a value above 32 when it started the program.
    if (reinterpret_cast<INT_PTR>(ShellExecuteA(NULL, "open", "notepad.exe", file.c_str(), NULL, SW_SHOWNORMAL)) <= 32) {
        MessageBoxA(window, "Cannot start Notepad.", "OpCom", MB_ICONERROR);
    }
}

// Controls use the system font: the window does not import gdi32, which the import policy does not allow.
HWND makeControl(HWND parent, const char *kind, const char *text, DWORD style, int x, int y, int width, int height,
                 int id) {
    return CreateWindowExA(0, kind, text, WS_CHILD | WS_VISIBLE | style, x, y, width, height, parent,
                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleA(NULL), NULL);
}

void createControls(HWND window) {
    makeControl(window, "STATIC", "How the driver reaches the OP-COM cable:", 0, 16, 12, 420, 18, 0);
    makeControl(window, "BUTTON", "WinUSB (default)", WS_GROUP | WS_TABSTOP | BS_AUTORADIOBUTTON, 24, 34, 400, 20,
                ID_TRANSPORT_WINUSB);
    makeControl(window, "BUTTON", "D2XX (FTDI library)", WS_TABSTOP | BS_AUTORADIOBUTTON, 24, 58, 400, 20,
                ID_TRANSPORT_D2XX);
    makeControl(window, "BUTTON", "COM port", WS_TABSTOP | BS_AUTORADIOBUTTON, 24, 82, 400, 20, ID_TRANSPORT_COM);
    makeControl(window, "STATIC", "COM port (COM transport):", 0, 16, 116, 200, 18, 0);
    gComPort = makeControl(window, "EDIT", "", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 230, 112, 120, 22, ID_COM_PORT);
    makeControl(window, "STATIC", "Cable serial (optional):", 0, 16, 146, 210, 18, 0);
    gSerial = makeControl(window, "EDIT", "", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 230, 142, 160, 22, ID_SERIAL);
    gStatus = makeControl(window, "STATIC", "", 0, 16, 176, 420, 36, ID_STATUS);
    makeControl(window, "STATIC",
                "WinUSB needs the cable bound to WinUSB (winusb\\README.txt in the driver package). D2XX needs the "
                "cable on FTDI's driver. COM needs the cable's COM port.",
                0, 16, 214, 420, 34, 0);
    makeControl(window, "BUTTON", "Save", WS_TABSTOP | BS_DEFPUSHBUTTON, 16, 258, 100, 28, ID_SAVE);
    makeControl(window, "BUTTON", "Open opcom.ini", WS_TABSTOP | BS_PUSHBUTTON, 124, 258, 150, 28, ID_NOTEPAD);
    makeControl(window, "BUTTON", "Cancel", WS_TABSTOP | BS_PUSHBUTTON, 300, 258, 100, 28, ID_CANCEL);
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE:
        createControls(window);
        loadSettings(window);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_SAVE:
            save(window);
            return 0;
        case ID_NOTEPAD:
            openNotepad(window);
            return 0;
        case ID_CANCEL:
            DestroyWindow(window);
            return 0;
        }
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(window, message, wParam, lParam);
}

} // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR commandLine, int show) {
    const std::string option = "--config ";
    std::string arguments = commandLine ? commandLine : "";
    if (arguments.compare(0, option.size(), option) == 0) {
        gConfigOverride = arguments.substr(option.size());
        if (gConfigOverride.size() >= 2 && gConfigOverride.front() == '"' && gConfigOverride.back() == '"') {
            gConfigOverride = gConfigOverride.substr(1, gConfigOverride.size() - 2);
        }
    }
    WNDCLASSA windowClass = {};
    windowClass.lpfnWndProc = windowProc;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = "OpComConfig";
    windowClass.hCursor = LoadCursorA(NULL, IDC_ARROW);
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    if (!RegisterClassA(&windowClass)) {
        return 1;
    }
    HWND window = CreateWindowExA(0, "OpComConfig", "OpCom driver settings",
                                  WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT,
                                  468, 340, NULL, NULL, instance, NULL);
    if (!window) {
        return 1;
    }
    ShowWindow(window, show);
    UpdateWindow(window);
    MSG message;
    while (GetMessageA(&message, NULL, 0, 0) > 0) {
        if (!IsDialogMessageA(window, &message)) {
            TranslateMessage(&message);
            DispatchMessageA(&message);
        }
    }
    return static_cast<int>(message.wParam);
}
