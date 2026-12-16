// MTGPatcher - Motocross The Game launcher/login gate patcher
// Build: cl /nologo /O2 /MT /EHsc /std:c++17 /DUNICODE /D_UNICODE mtg_patcher.cpp /Fe:MTGPatcher.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>
#include <algorithm>

static const wchar_t* kExeName = L"MotocrossTheGameSteam-Win64-Shipping.exe";

// File offset = 0x600 + (VA - 0x140001000) for .text
static uint64_t vaToOffset(uint64_t va) {
    return 0x600ull + (va - 0x140001000ull);
}

struct Patch {
    uint64_t va;
    std::vector<uint8_t> orig;
    std::vector<uint8_t> patched;
    const wchar_t* desc;
};

static std::vector<Patch> buildPatches() {
    return {
        { 0x14535E790ull, {0x48,0x89,0x5C,0x24,0x10}, {0xB0,0x01,0xC3,0x90,0x90},
          L"EAC availability check -> return true (bypasses Error 2 launcher check)" },
        { 0x1454D0760ull, {0x66,0xC7,0x83,0xB9,0x00,0x00,0x00,0x01,0x03}, {0xC6,0x83,0xB8,0x00,0x00,0x00,0x01,0x90,0x90},
          L"login error handler -> set bLoggedIn=1 (lets the menu proceed past CONNECTING)" },
        { 0x143AE4C60ull, {0x48}, {0xC3},
          L"engine transition-message draw -> ret (part of verified working exe)" },
        { 0x1450EFC7Bull, {0xE8,0xF0,0x9E,0xF9,0xFF}, {0xB8,0x01,0x00,0x00,0x00},
          L"inner P2P check -> true (part of verified working exe)" },
        { 0x1454E3700ull, {0x48,0x89,0x5C}, {0xB0,0x01,0xC3},
          L"IsUserOnline -> true (part of verified working exe)" },
    };
}

static std::wstring trim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n' || s[a] == L'"')) ++a;
    while (b > a && (s[b-1] == L' ' || s[b-1] == L'\t' || s[b-1] == L'\r' || s[b-1] == L'\n' || s[b-1] == L'"')) --b;
    return s.substr(a, b - a);
}

static bool fileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static bool dirExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring joinPath(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (a.back() == L'\\' || a.back() == L'/') return a + b;
    return a + L"\\" + b;
}

static std::wstring exeDirOf(const std::wstring& exePath) {
    size_t pos = exePath.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : exePath.substr(0, pos);
}

// Resolve user input (exe file or any folder inside the game) to the target exe.
static bool resolveExePath(const std::wstring& rawInput, std::wstring& out) {
    std::wstring in = trim(rawInput);
    if (in.empty()) return false;
    if (fileExists(in)) { out = in; return true; }

    std::vector<std::wstring> candidates;
    if (dirExists(in)) {
        candidates.push_back(joinPath(in, kExeName));
        candidates.push_back(joinPath(joinPath(in, L"Win64"), kExeName));
        candidates.push_back(joinPath(joinPath(in, L"Binaries"), joinPath(L"Win64", kExeName)));
        candidates.push_back(joinPath(joinPath(in, L"MotocrossTheGame"), joinPath(L"Binaries", joinPath(L"Win64", kExeName))));
    }
    for (auto& c : candidates) {
        if (fileExists(c)) { out = c; return true; }
    }
    return false;
}

static bool readAt(HANDLE h, uint64_t off, void* buf, DWORD n) {
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)off;
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
    DWORD got = 0;
    return ReadFile(h, buf, n, &got, nullptr) && got == n;
}
static bool writeAt(HANDLE h, uint64_t off, const void* buf, DWORD n) {
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)off;
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
    DWORD put = 0;
    return WriteFile(h, buf, n, &put, nullptr) && put == n;
}

static bool writeAppIdFile(const std::wstring& exeDir) {
    std::wstring p = joinPath(exeDir, L"steam_appid.txt");
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const char* data = "3188660";
    DWORD put = 0;
    BOOL ok = WriteFile(h, data, 7, &put, nullptr);
    CloseHandle(h);
    return ok && put == 7;
}

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::wcout << L"==============================================\n";
    std::wcout << L"  MTG Patcher - Motocross The Game\n";
    std::wcout << L"==============================================\n\n";

    std::wstring input;
    if (argc > 1) {
        input = argv[1];
        for (int i = 2; i < argc; ++i) { input += L" "; input += argv[i]; }
    } else {
        std::wcout << L"Drag & drop MotocrossTheGameSteam-Win64-Shipping.exe here (or the game folder),\n";
        std::wcout << L"then press Enter: ";
        std::getline(std::wcin, input);
    }

    std::wstring exePath;
    if (!resolveExePath(input, exePath)) {
        std::wcout << L"\n[ERROR] Could not find " << kExeName << L"\n";
        std::wcout << L"        from: " << trim(input) << L"\n";
        std::wcout << L"Give the full path to the exe, or to the 'Motocross The Game' / 'Win64' folder.\n";
        return 1;
    }
    std::wcout << L"\nTarget: " << exePath << L"\n";

    HANDLE h = CreateFileW(exePath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        std::wcout << L"\n[ERROR] Cannot open file for writing (error " << e << L").\n";
        if (e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION)
            std::wcout << L"        Close the game first, then run the patcher again.\n";
        else if (e == ERROR_ACCESS_DENIED)
            std::wcout << L"        Right-click the patcher and choose 'Run as administrator', or check the file isn't read-only.\n";
        return 1;
    }

    LARGE_INTEGER sz; GetFileSizeEx(h, &sz);
    std::wcout << L"Size:   " << sz.QuadPart << L" bytes\n";

    auto patches = buildPatches();
    struct Op { uint64_t off; std::vector<uint8_t> bytes; const wchar_t* desc; };
    std::vector<Op> toApply;
    bool anyMismatch = false, allPatched = true;

    for (auto& p : patches) {
        uint64_t off = vaToOffset(p.va);
        std::vector<uint8_t> cur(p.orig.size());
        if (!readAt(h, off, cur.data(), (DWORD)cur.size())) {
            std::wcout << L"[ERROR] Read failed at 0x" << std::hex << p.va << std::dec << L"\n";
            CloseHandle(h); return 1;
        }
        if (cur == p.patched) {
            std::wcout << L"  [OK already]  0x" << std::hex << p.va << std::dec << L"  " << p.desc << L"\n";
        } else if (cur == p.orig) {
            allPatched = false;
            std::wcout << L"  [will patch]  0x" << std::hex << p.va << std::dec << L"  " << p.desc << L"\n";
            toApply.push_back({ off, p.patched, p.desc });
        } else {
            anyMismatch = true;
            std::wcout << L"  [MISMATCH]    0x" << std::hex << p.va << std::dec << L"  expected bytes not found\n";
        }
    }

    if (anyMismatch) {
        std::wcout << L"\n[ERROR] This exe doesn't match a supported Motocross The Game version.\n";
        std::wcout << L"        Nothing was changed.\n";
        CloseHandle(h); return 2;
    }

    if (allPatched) {
        std::wcout << L"\nAlready patched - nothing to do.\n";
        CloseHandle(h);
        std::wstring dir = exeDirOf(exePath);
        if (writeAppIdFile(dir)) std::wcout << L"steam_appid.txt ensured next to the exe (3188660).\n";
        std::wcout << L"\nRun the game directly (NOT via Steam Play / EAC launcher):\n  " << exePath << L"\n";
        return 0;
    }

    // Backup before writing anything
    std::wstring backupPath = exePath + L".bak";
    if (!fileExists(backupPath)) {
        if (!CopyFileW(exePath.c_str(), backupPath.c_str(), TRUE)) {
            std::wcout << L"\n[ERROR] Could not create backup " << backupPath << L" (error " << GetLastError() << L").\n";
            std::wcout << L"        Nothing was changed.\n";
            CloseHandle(h); return 1;
        }
        std::wcout << L"\nBackup created: " << backupPath << L"\n";
    } else {
        std::wcout << L"\nBackup already exists: " << backupPath << L"\n";
    }

    for (auto& op : toApply) {
        if (!writeAt(h, op.off, op.bytes.data(), (DWORD)op.bytes.size())) {
            std::wcout << L"\n[ERROR] Write failed at offset 0x" << std::hex << op.off << std::dec << L" (error " << GetLastError() << L").\n";
            std::wcout << L"        The exe may be partially patched; restore from " << backupPath << L"\n";
            CloseHandle(h); return 1;
        }
    }
    FlushFileBuffers(h);
    CloseHandle(h);

    // Make sure the game gets the right Steam App ID when launched directly.
    std::wstring dir = exeDirOf(exePath);
    bool appid = writeAppIdFile(dir);
    // Also place it at the game root (two levels above Binaries\Win64), if that layout exists.
    std::wstring root = dir;
    for (int i = 0; i < 2; ++i) {
        size_t pos = root.find_last_of(L"\\/");
        if (pos == std::wstring::npos) { root.clear(); break; }
        root = root.substr(0, pos);
    }
    if (!root.empty() && dirExists(root)) {
        HANDLE rh = CreateFileW(joinPath(root, L"steam_appid.txt").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (rh != INVALID_HANDLE_VALUE) { DWORD put = 0; WriteFile(rh, "3188660", 7, &put, nullptr); CloseHandle(rh); }
    }

    std::wcout << L"\n[DONE] Patched successfully!\n";
    if (appid) std::wcout << L"steam_appid.txt written next to the exe (3188660).\n";
    std::wcout << L"\nHow to play:\n";
    std::wcout << L"  1. Launch the game directly (double-click the exe, or use the provided launcher bat).\n";
    std::wcout << L"     Do NOT use the Steam Play button / EAC launcher.\n";
    std::wcout << L"  2. Click AGREE on the disclaimer, then AGREE on the Early Access notice.\n";
    std::wcout << L"  3. After a brief CONNECTING... the main menu opens.\n";
    return 0;
}
