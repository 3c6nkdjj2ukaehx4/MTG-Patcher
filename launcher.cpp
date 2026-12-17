// launcher.cpp - Motocross The Game launcher + in-memory patch helper
//
// What it does
//   1. Stores the game's executable directory in "game_directory.txt" next to
//      this launcher (asked once, or passed as an argument).
//   2. Starts MotocrossTheGameSteam-Win64-Shipping.exe directly, skipping the
//      Steam/EAC bootstrapper.
//   3. Signature-scans the game exe and applies the required patches to the
//      running process's memory (the file on disk is never modified, so the
//      SteamStub integrity check keeps passing).
//
// The two memory patches:
//   * EAC availability check -> always return true (bypasses Error 2).
//   * Login error handler    -> sets bLoggedIn = 1 instead of reporting the
//                               login failure, so the login widget moves on
//                               to the main menu instead of sitting on the
//                               "CONNECTING..." popup.
//
// Build:
//   cl /nologo /O2 /MT /EHsc /std:c++17 /DUNICODE /D_UNICODE launcher.cpp /Fe:..\build\Launcher.exe

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>

#include <algorithm>
#include <clocale>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "user32.lib")

namespace {

constexpr wchar_t kGameExeName[] = L"MotocrossTheGameSteam-Win64-Shipping.exe";
constexpr wchar_t kGameDirFile[] = L"game_directory.txt";
constexpr wchar_t kSteamAppId[] = L"3188660";

// ---------------------------------------------------------------------------
// Console output helpers
// ---------------------------------------------------------------------------

constexpr wchar_t kCyan[] = L"\x1b[1;36m";
constexpr wchar_t kDim[] = L"\x1b[90m";
constexpr wchar_t kGreen[] = L"\x1b[1;32m";
constexpr wchar_t kYellow[] = L"\x1b[1;33m";
constexpr wchar_t kRed[] = L"\x1b[1;31m";

bool gColor = false;

void enableAnsiColors() {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (out != INVALID_HANDLE_VALUE && GetConsoleMode(out, &mode) &&
        SetConsoleMode(out, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) {
        gColor = true;
    }
}

void color(const wchar_t* code) {
    if (gColor) std::wcout << code;
}

void resetColor() { color(L"\x1b[0m"); }

void statusOk() {
    color(kGreen);
    std::wcout << L"  ✓ ";
    resetColor();
}

void statusInfo() {
    color(kCyan);
    std::wcout << L"  › ";
    resetColor();
}

void statusWarn() {
    color(kYellow);
    std::wcout << L"  ! ";
    resetColor();
}

void statusErr() {
    color(kRed);
    std::wcout << L"  ✗ ";
    resetColor();
}

void printRule() {
    color(kDim);
    std::wcout << L"  ────────────────────────────────────────────────\n";
    resetColor();
}

void printBanner() {
    constexpr size_t kInner = 46;
    std::wstring title = L"   MOTOCROSS THE GAME  ·  Launcher";
    if (title.size() < kInner) title.append(kInner - title.size(), L' ');

    color(kCyan);
    std::wcout << L"  ╔" << std::wstring(kInner, L'═') << L"╗\n"
               << L"  ║" << title << L"║\n"
               << L"  ╚" << std::wstring(kInner, L'═') << L"╝\n";
    resetColor();
    std::wcout << L"\n";
}

// ---------------------------------------------------------------------------
// Small string / filesystem helpers
// ---------------------------------------------------------------------------

std::wstring trim(std::wstring text) {
    auto isSpace = [](wchar_t c) {
        return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L'"' || c == 0xFEFF;
    };
    size_t first = 0;
    size_t last = text.size();
    while (first < last && isSpace(text[first])) ++first;
    while (last > first && isSpace(text[last - 1])) --last;
    return text.substr(first, last - first);
}

bool fileExists(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

bool directoryExists(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring joinPath(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) return name;
    if (dir.back() == L'\\' || dir.back() == L'/') return dir + name;
    return dir + L"\\" + name;
}

std::wstring parentDirectory(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : path.substr(0, slash);
}

std::wstring launcherDirectory() {
    wchar_t buffer[4096];
    DWORD length = GetModuleFileNameW(nullptr, buffer, (DWORD)std::size(buffer));
    if (length == 0) return L".";
    return parentDirectory(std::wstring(buffer, length));
}

std::string toUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), nullptr, 0, nullptr, nullptr);
    std::string out(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring fromUtf8(const std::string& utf8) {
    if (utf8.empty()) return {};
    int size = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), nullptr, 0);
    std::wstring out(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), out.data(), size);
    return out;
}

bool writeTextFile(const std::wstring& path, const std::wstring& content) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    std::string bytes = toUtf8(content);
    DWORD written = 0;
    BOOL ok = WriteFile(file, bytes.data(), (DWORD)bytes.size(), &written, nullptr);
    CloseHandle(file);
    return ok && written == bytes.size();
}

bool readTextFile(const std::wstring& path, std::wstring& content) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER size;
    if (!GetFileSizeEx(file, &size) || size.QuadPart > (1 << 20)) {
        CloseHandle(file);
        return false;
    }

    std::string bytes((size_t)size.QuadPart, '\0');
    DWORD read = 0;
    BOOL ok = ReadFile(file, bytes.data(), (DWORD)bytes.size(), &read, nullptr);
    CloseHandle(file);
    if (!ok) return false;
    bytes.resize(read);

    if (bytes.size() >= 2 && (unsigned char)bytes[0] == 0xFF && (unsigned char)bytes[1] == 0xFE) {
        content.assign((const wchar_t*)(bytes.data() + 2), (bytes.size() - 2) / 2);
    } else {
        if (bytes.size() >= 3 && (unsigned char)bytes[0] == 0xEF &&
            (unsigned char)bytes[1] == 0xBB && (unsigned char)bytes[2] == 0xBF) {
            bytes.erase(0, 3);
        }
        content = fromUtf8(bytes);
    }
    content = trim(content);
    return true;
}

// Accepts either the exe itself or any folder inside the game install.
bool resolveGameExe(const std::wstring& input, std::wstring& exePath) {
    std::wstring path = trim(input);
    if (path.empty()) return false;

    if (fileExists(path)) {
        exePath = path;
        return true;
    }

    if (directoryExists(path)) {
        // Accept the main game folder, or any sub-folder (MotocrossTheGame, Binaries, Win64).
        const std::wstring candidates[] = {
            joinPath(joinPath(joinPath(path, L"MotocrossTheGame"), L"Binaries"), joinPath(L"Win64", kGameExeName)),
            joinPath(joinPath(path, L"Binaries"), joinPath(L"Win64", kGameExeName)),
            joinPath(joinPath(path, L"Win64"), kGameExeName),
            joinPath(path, kGameExeName),
        };
        for (const auto& candidate : candidates) {
            if (fileExists(candidate)) {
                exePath = candidate;
                return true;
            }
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Minimal PE image + signature scanning
// ---------------------------------------------------------------------------

struct Section {
    std::string name;
    uint32_t rva = 0;
    uint32_t rawOffset = 0;
    uint32_t rawSize = 0;
};

class PEImage {
public:
    bool load(const std::wstring& path) {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) return false;

        std::streamoff fileSize = file.tellg();
        if (fileSize < 0x1000) return false;
        file.seekg(0);

        data_.resize((size_t)fileSize);
        if (!file.read((char*)data_.data(), fileSize)) return false;

        auto* dos = (IMAGE_DOS_HEADER*)data_.data();
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        if (dos->e_lfanew <= 0 || (size_t)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS64) > data_.size()) return false;

        auto* nt = (IMAGE_NT_HEADERS64*)(data_.data() + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
        if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;

        imageBase_ = nt->OptionalHeader.ImageBase;
        exceptionRva_ = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION].VirtualAddress;
        exceptionSize_ = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION].Size;

        auto* headers = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            Section section;
            char name[9] = {};
            std::memcpy(name, headers[i].Name, 8);
            section.name = name;
            section.rva = headers[i].VirtualAddress;
            section.rawOffset = headers[i].PointerToRawData;
            section.rawSize = headers[i].SizeOfRawData;
            sections_.push_back(section);
            if (section.name == ".text") {
                text_ = section;
                hasText_ = true;
            }
        }

        if (!hasText_ || (size_t)text_.rawOffset + text_.rawSize > data_.size()) return false;
        return true;
    }

    const uint8_t* textBytes() const { return data_.data() + text_.rawOffset; }
    size_t textSize() const { return text_.rawSize; }
    uint32_t textRva() const { return text_.rva; }
    uint32_t textFileOffset() const { return text_.rawOffset; }
    const std::vector<uint8_t>& data() const { return data_; }

    bool rvaToOffset(uint32_t rva, size_t& offset) const {
        for (const auto& section : sections_) {
            if (rva >= section.rva && rva < section.rva + section.rawSize) {
                offset = (size_t)section.rawOffset + (rva - section.rva);
                return true;
            }
        }
        return false;
    }

    bool offsetToRva(size_t offset, uint32_t& rva) const {
        for (const auto& section : sections_) {
            if (offset >= section.rawOffset && offset < (size_t)section.rawOffset + section.rawSize) {
                rva = section.rva + (uint32_t)(offset - section.rawOffset);
                return true;
            }
        }
        return false;
    }

    // Finds the start of the function that contains refRva using the .pdata table.
    bool functionStart(uint32_t refRva, uint32_t& functionRva) const {
        size_t tableOffset = 0;
        if (!exceptionRva_ || !exceptionSize_ || !rvaToOffset(exceptionRva_, tableOffset)) return false;

        bool found = false;
        uint32_t best = 0;
        for (uint32_t i = 0; i + 12 <= exceptionSize_; i += 12) {
            if (tableOffset + i + 12 > data_.size()) break;
            uint32_t begin = *(const uint32_t*)(data_.data() + tableOffset + i);
            uint32_t end = *(const uint32_t*)(data_.data() + tableOffset + i + 4);
            if (begin && end && begin <= refRva && refRva < end) {
                if (!found || begin < best) {
                    best = begin;
                    found = true;
                }
            }
        }
        if (found) functionRva = best;
        return found;
    }

    // Finds every place in .text where a RIP-relative disp32 points at targetRva.
    std::vector<uint32_t> ripReferences(uint32_t targetRva) const {
        std::vector<uint32_t> result;
        const uint8_t* text = textBytes();
        const size_t size = textSize();
        const int64_t textBase = (int64_t)text_.rva;
        for (size_t i = 0; i + 4 <= size; ++i) {
            int32_t displacement;
            std::memcpy(&displacement, text + i, 4);
            if (textBase + (int64_t)i + 4 + (int64_t)displacement == (int64_t)targetRva) {
                result.push_back((uint32_t)(textBase + (int64_t)i));
            }
        }
        return result;
    }

private:
    std::vector<uint8_t> data_;
    std::vector<Section> sections_;
    Section text_;
    bool hasText_ = false;
    uint64_t imageBase_ = 0;
    uint32_t exceptionRva_ = 0;
    uint32_t exceptionSize_ = 0;
};

struct Patch {
    uint32_t rva = 0;
    std::vector<uint8_t> bytes;
    std::wstring description;
};

constexpr int32_t kMinStructOffset = 0x20;
constexpr int32_t kMaxStructOffset = 0x4000;

// Locates the EAC availability check by finding the function that references
// "EAC check: anti-cheat client interface is null ..." and patches its entry
// to return true.
bool findEacCheckPatch(const PEImage& pe, Patch& patch, std::wstring& error) {
    static const char needle[] = "EAC check: anti-cheat client interface is null";
    const uint8_t* needleBytes = (const uint8_t*)needle;
    const size_t needleLength = sizeof(needle) - 1;

    const auto& data = pe.data();
    auto found = std::search(data.begin(), data.end(), needleBytes, needleBytes + needleLength);
    if (found == data.end()) {
        error = L"EAC check string not found";
        return false;
    }

    uint32_t stringRva = 0;
    if (!pe.offsetToRva((size_t)(found - data.begin()), stringRva)) {
        error = L"could not map the EAC check string";
        return false;
    }

    auto references = pe.ripReferences(stringRva);
    if (references.empty()) {
        error = L"no code reference to the EAC check string";
        return false;
    }

    bool haveFunction = false;
    uint32_t functionRva = 0;
    for (uint32_t reference : references) {
        uint32_t candidate = 0;
        if (pe.functionStart(reference, candidate) && (!haveFunction || candidate < functionRva)) {
            functionRva = candidate;
            haveFunction = true;
        }
    }
    if (!haveFunction) {
        error = L"could not find the EAC check function bounds";
        return false;
    }

    patch.rva = functionRva;
    patch.bytes = { 0xB0, 0x01, 0xC3, 0x90, 0x90 }; // mov al, 1 ; ret
    patch.description = L"EAC availability check -> return true";
    return true;
}

struct ByteStore {
    size_t fileOffset = 0;
    uint8_t modrm = 0;
    int32_t displacement = 0;
    uint8_t immediate = 0;
};

// Locates a "mov byte ptr [reg + disp32], imm8" instruction.
bool decodeByteStore(const uint8_t* text, size_t textSize, size_t index, ByteStore& store) {
    if (index + 7 > textSize || text[index] != 0xC6) return false;
    uint8_t modrm = text[index + 1];
    if ((modrm & 0xF8) != 0x80) return false; // mod=10, reg=000

    int32_t displacement;
    std::memcpy(&displacement, text + index + 2, 4);
    uint8_t immediate = text[index + 6];
    if (displacement < kMinStructOffset || displacement > kMaxStructOffset) return false;
    if (immediate < 1 || immediate > 15) return false;

    store = { index, modrm, displacement, immediate };
    return true;
}

// Newer builds use two separate byte stores:
//   mov byte ptr [reg + D], 3      ; error code = StormancerLoginFailed
//   mov byte ptr [reg + D - 1], 1  ; error flag
// We set bLoggedIn (error flag offset - 1) instead and drop the flag store.
bool findLoginHandlerNewStyle(const PEImage& pe, std::vector<Patch>& patches) {
    const uint8_t* text = pe.textBytes();
    const size_t size = pe.textSize();
    const uint32_t textFileOffset = pe.textFileOffset();

    std::vector<ByteStore> stores;
    for (size_t i = 0; i + 7 <= size; ++i) {
        ByteStore store;
        if (!decodeByteStore(text, size, i, store)) continue;
        store.fileOffset = (size_t)textFileOffset + store.fileOffset;
        stores.push_back(store);
    }

    std::vector<std::pair<ByteStore, ByteStore>> pairs;
    for (const auto& code : stores) {
        if (code.immediate != 3) continue;
        for (const auto& flag : stores) {
            if (flag.immediate == 1 && flag.displacement == code.displacement - 1 &&
                flag.fileOffset > code.fileOffset && flag.fileOffset - code.fileOffset <= 256) {
                pairs.push_back({ code, flag });
            }
        }
    }
    if (pairs.size() != 1) return false;

    const ByteStore& code = pairs[0].first;
    const ByteStore& flag = pairs[0].second;
    int32_t loggedInOffset = flag.displacement - 1;

    Patch setLoggedIn;
    pe.offsetToRva(code.fileOffset, setLoggedIn.rva);
    setLoggedIn.bytes = { 0xC6, code.modrm, 0, 0, 0, 0, 0x01 };
    std::memcpy(&setLoggedIn.bytes[2], &loggedInOffset, 4);
    setLoggedIn.description = L"login error handler -> set bLoggedIn = 1";
    patches.push_back(setLoggedIn);

    Patch skipFlag;
    pe.offsetToRva(flag.fileOffset, skipFlag.rva);
    skipFlag.bytes.assign(7, 0x90);
    skipFlag.description = L"login error handler -> skip the error flag store";
    patches.push_back(skipFlag);
    return true;
}

// Older builds use one word store:
//   mov word ptr [reg + F], 0x0301   ; byte F = flag 1, byte F+1 = error code 3
// The FString field at F+7 is referenced nearby, which filters out false matches.
bool findLoginHandlerOldStyle(const PEImage& pe, std::vector<Patch>& patches) {
    const uint8_t* text = pe.textBytes();
    const size_t size = pe.textSize();

    struct WordStore {
        size_t index = 0;
        uint8_t modrm = 0;
        int32_t displacement = 0;
    };
    std::vector<WordStore> matches;

    for (size_t i = 0; i + 9 <= size; ++i) {
        if (text[i] != 0x66 || text[i + 1] != 0xC7) continue; // mov r/m16, imm16
        uint8_t modrm = text[i + 2];
        if ((modrm & 0xF8) != 0x80) continue;

        int32_t displacement;
        std::memcpy(&displacement, text + i + 3, 4);
        uint16_t immediate;
        std::memcpy(&immediate, text + i + 7, 2);
        if (displacement < kMinStructOffset || displacement > kMaxStructOffset || immediate != 0x0301) continue;

        bool hasStringFieldReference = false;
        size_t searchStart = i > 0x120 ? i - 0x120 : 0;
        for (size_t j = searchStart; j + 4 <= i; ++j) {
            int32_t value;
            std::memcpy(&value, text + j, 4);
            if (value == displacement + 7) {
                hasStringFieldReference = true;
                break;
            }
        }
        if (hasStringFieldReference) matches.push_back({ i, modrm, displacement });
    }

    if (matches.size() != 1) return false;

    const WordStore& match = matches[0];
    int32_t loggedInOffset = match.displacement - 1;
    Patch patch;
    pe.offsetToRva((size_t)pe.textFileOffset() + match.index, patch.rva);
    patch.bytes = { 0xC6, match.modrm, 0, 0, 0, 0, 0x01, 0x90, 0x90 };
    std::memcpy(&patch.bytes[2], &loggedInOffset, 4);
    patch.description = L"login error handler -> set bLoggedIn = 1";
    patches.push_back(patch);
    return true;
}

bool findLoginHandlerPatches(const PEImage& pe, std::vector<Patch>& patches, std::wstring& error) {
    if (findLoginHandlerNewStyle(pe, patches)) return true;
    patches.clear();
    if (findLoginHandlerOldStyle(pe, patches)) return true;
    patches.clear();
    error = L"login error handler signature not found or ambiguous";
    return false;
}

// ---------------------------------------------------------------------------
// Process helpers
// ---------------------------------------------------------------------------

bool hasVisibleWindow(DWORD pid) {
    struct Search {
        DWORD pid;
        bool found;
    } search{ pid, false };

    EnumWindows([](HWND window, LPARAM param) -> BOOL {
        Search* search = (Search*)param;
        DWORD windowPid = 0;
        GetWindowThreadProcessId(window, &windowPid);
        if (windowPid == search->pid && IsWindowVisible(window)) {
            wchar_t title[128];
            if (GetWindowTextW(window, title, 128) > 0) {
                search->found = true;
                return FALSE;
            }
        }
        return TRUE;
    }, (LPARAM)&search);
    return search.found;
}

bool mainModuleBase(HANDLE process, DWORD pid, const std::wstring& moduleName, uint64_t& base) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snapshot != INVALID_HANDLE_VALUE) {
        MODULEENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        if (Module32FirstW(snapshot, &entry)) {
            do {
                if (_wcsicmp(entry.szModule, moduleName.c_str()) == 0) {
                    base = (uint64_t)(uintptr_t)entry.modBaseAddr;
                    CloseHandle(snapshot);
                    return true;
                }
            } while (Module32NextW(snapshot, &entry));
        }
        CloseHandle(snapshot);
    }

    HMODULE modules[1024];
    DWORD needed = 0;
    if (EnumProcessModules(process, modules, sizeof(modules), &needed)) {
        DWORD count = needed / sizeof(HMODULE);
        if (count > 1024) count = 1024;
        for (DWORD i = 0; i < count; ++i) {
            wchar_t name[MAX_PATH];
            if (GetModuleBaseNameW(process, modules[i], name, MAX_PATH) &&
                _wcsicmp(name, moduleName.c_str()) == 0) {
                MODULEINFO info{};
                if (GetModuleInformation(process, modules[i], &info, sizeof(info))) {
                    base = (uint64_t)(uintptr_t)info.lpBaseOfDll;
                    return true;
                }
            }
        }
    }
    return false;
}

bool applyPatch(HANDLE process, uint64_t moduleBase, const Patch& patch, std::wstring& error) {
    auto* address = (uint8_t*)(uintptr_t)(moduleBase + patch.rva);
    DWORD oldProtect = 0;
    if (!VirtualProtectEx(process, address, patch.bytes.size(), PAGE_EXECUTE_READWRITE, &oldProtect)) {
        error = L"VirtualProtectEx failed (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    SIZE_T written = 0;
    BOOL ok = WriteProcessMemory(process, address, patch.bytes.data(), patch.bytes.size(), &written);
    DWORD ignored = 0;
    VirtualProtectEx(process, address, patch.bytes.size(), oldProtect, &ignored);

    if (!ok || written != patch.bytes.size()) {
        error = L"WriteProcessMemory failed (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    FlushInstructionCache(process, address, patch.bytes.size());
    return true;
}

void ensureSteamAppId(const std::wstring& gameExeDir) {
    writeTextFile(joinPath(gameExeDir, L"steam_appid.txt"), kSteamAppId);

    // Also try the game root (three folders above Win64).
    std::wstring root = gameExeDir;
    for (int i = 0; i < 3; ++i) {
        size_t slash = root.find_last_of(L"\\/");
        if (slash == std::wstring::npos) {
            root.clear();
            break;
        }
        root = root.substr(0, slash);
    }
    if (!root.empty() && directoryExists(root)) {
        writeTextFile(joinPath(root, L"steam_appid.txt"), kSteamAppId);
    }
}

// ---------------------------------------------------------------------------
// Driver
// ---------------------------------------------------------------------------

// Diagnostic mode: Launcher.exe --scan <exe-or-folder>
int runScanMode(const std::wstring& input) {
    std::wstring exePath;
    if (!resolveGameExe(input, exePath)) {
        statusErr();
        std::wcout << L"Game exe not found from: " << trim(input) << L"\n";
        return 1;
    }

    PEImage pe;
    if (!pe.load(exePath)) {
        statusErr();
        std::wcout << L"Could not read/parse: " << exePath << L"\n";
        return 1;
    }

    std::wcout << L"  Scanning ";
    color(kDim);
    std::wcout << exePath;
    resetColor();
    std::wcout << L"\n\n";

    std::wstring error;
    Patch eac;
    if (!findEacCheckPatch(pe, eac, error)) {
        statusErr();
        std::wcout << L"EAC check: " << error << L"\n";
        return 2;
    }
    statusOk();
    std::wcout << L"EAC check       ";
    color(kDim);
    std::wcout << L"RVA 0x" << std::hex << eac.rva << std::dec;
    resetColor();
    std::wcout << L"\n";

    std::vector<Patch> loginPatches;
    if (!findLoginHandlerPatches(pe, loginPatches, error)) {
        statusErr();
        std::wcout << L"Login handler: " << error << L"\n";
        return 2;
    }
    for (const auto& patch : loginPatches) {
        statusOk();
        std::wcout << L"Login handler   ";
        color(kDim);
        std::wcout << L"RVA 0x" << std::hex << patch.rva << std::dec;
        resetColor();
        std::wcout << L"  " << patch.description << L"\n";
    }

    std::wcout << L"\n";
    statusOk();
    std::wcout << L"All signatures found.\n";
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    std::setlocale(LC_ALL, ".UTF-8"); // make std::wcout emit UTF-8 box/status glyphs
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleTitleW(L"Motocross The Game - Launcher");
    enableAnsiColors();
    printBanner();

    if (argc > 2 && std::wstring(argv[1]) == L"--scan") {
        std::wstring input = argv[2];
        for (int i = 3; i < argc; ++i) {
            input += L" ";
            input += argv[i];
        }
        return runScanMode(input);
    }

    const std::wstring launcherDir = launcherDirectory();
    const std::wstring dirFile = joinPath(launcherDir, kGameDirFile);
    std::wstring exePath;
    std::wstring gameDir;

    if (argc > 1) {
        std::wstring input = argv[1];
        for (int i = 2; i < argc; ++i) {
            input += L" ";
            input += argv[i];
        }
        if (!resolveGameExe(input, exePath)) {
            statusErr();
            std::wcout << L"Could not find " << kGameExeName << L" from: " << trim(input) << L"\n";
            return 1;
        }
        gameDir = parentDirectory(exePath);
        writeTextFile(dirFile, gameDir);
    } else {
        std::wstring savedDir;
        if (readTextFile(dirFile, savedDir) && !savedDir.empty()) {
            std::wstring candidate = joinPath(savedDir, kGameExeName);
            if (fileExists(candidate)) {
                exePath = candidate;
                gameDir = savedDir;
            }
        }

        if (exePath.empty()) {
            std::wcout << L"  No saved game folder yet.\n";
            for (int attempts = 0; exePath.empty() && attempts < 5; ++attempts) {
                std::wcout << L"\n  Paste your Motocross The Game folder:\n";
                color(kDim);
                std::wcout << L"    C:\\Program Files (x86)\\Steam\\steamapps\\common\\Motocross The Game\n";
                resetColor();
                color(kCyan);
                std::wcout << L"\n  Folder > ";
                resetColor();
                std::wstring line;
                if (!std::getline(std::wcin, line)) {
                    std::wcout << L"\n";
                    break;
                }

                if (resolveGameExe(line, exePath)) {
                    gameDir = parentDirectory(exePath);
                    std::wcout << L"\n";
                    if (writeTextFile(dirFile, gameDir)) {
                        statusOk();
                        std::wcout << L"Saved to " << dirFile << L"\n";
                    }
                } else {
                    std::wcout << L"\n";
                    statusErr();
                    std::wcout << L"Could not find " << kGameExeName << L" there. Try again.\n";
                }
            }
            if (exePath.empty()) {
                statusErr();
                std::wcout << L"No game folder selected.\n";
                return 1;
            }
        }
    }

    std::wcout << L"\n";
    color(kDim);
    std::wcout << L"  Game   ";
    resetColor();
    std::wcout << exePath << L"\n\n";

    // Read the exe once for signature scanning; the file on disk is never changed.
    PEImage pe;
    if (!pe.load(exePath)) {
        statusErr();
        std::wcout << L"Could not read/parse the game exe.\n";
        return 1;
    }

    std::vector<Patch> patches;
    std::wstring error;

    Patch eacPatch;
    if (!findEacCheckPatch(pe, eacPatch, error)) {
        statusErr();
        std::wcout << L"Signature scan failed: " << error << L"\n";
        return 2;
    }
    patches.push_back(eacPatch);

    std::vector<Patch> loginPatches;
    if (!findLoginHandlerPatches(pe, loginPatches, error)) {
        statusErr();
        std::wcout << L"Signature scan failed: " << error << L"\n";
        return 2;
    }
    for (const auto& patch : loginPatches) patches.push_back(patch);

    std::wcout << L"  Patch sites found:\n";
    for (const auto& patch : patches) {
        statusOk();
        std::wcout << patch.description;
        color(kDim);
        std::wcout << L"  @ 0x" << std::hex << patch.rva << std::dec;
        resetColor();
        std::wcout << L"\n";
    }

    ensureSteamAppId(gameDir);

    std::wstring commandLine = L"\"" + exePath + L"\" MotocrossTheGame";
    std::vector<wchar_t> commandBuffer(commandLine.begin(), commandLine.end());
    commandBuffer.push_back(0);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION processInfo{};

    std::wcout << L"\n";
    statusInfo();
    std::wcout << L"Launching game ";
    color(kDim);
    std::wcout << L"(without the EAC bootstrapper)";
    resetColor();
    std::wcout << L"\n";
    if (!CreateProcessW(exePath.c_str(), commandBuffer.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        gameDir.c_str(), &startup, &processInfo)) {
        statusErr();
        std::wcout << L"CreateProcess failed (" << GetLastError() << L").\n";
        return 3;
    }
    statusInfo();
    std::wcout << L"Started process ";
    color(kDim);
    std::wcout << L"pid " << processInfo.dwProcessId;
    resetColor();
    std::wcout << L"\n\n  Waiting for the game window";

    const DWORD pid = processInfo.dwProcessId;
    bool windowSeen = false;
    ULONGLONG startTime = GetTickCount64();
    ULONGLONG lastDot = 0;
    while (GetTickCount64() - startTime < 90000) {
        if (WaitForSingleObject(processInfo.hProcess, 0) != WAIT_TIMEOUT) {
            DWORD exitCode = 0;
            GetExitCodeProcess(processInfo.hProcess, &exitCode);
            std::wcout << L"\n\n";
            statusErr();
            std::wcout << L"Game exited early (code " << exitCode << L").\n";
            CloseHandle(processInfo.hThread);
            CloseHandle(processInfo.hProcess);
            return 4;
        }
        if (hasVisibleWindow(pid)) {
            windowSeen = true;
            break;
        }
        ULONGLONG now = GetTickCount64();
        if (now - lastDot >= 500) {
            lastDot = now;
            color(kDim);
            std::wcout << L".";
            resetColor();
            std::wcout.flush();
        }
        Sleep(100);
    }
    std::wcout << L"\n";
    if (windowSeen) {
        statusOk();
        std::wcout << L"Game window is up.\n";
        Sleep(700); // let startup settle
    } else {
        statusWarn();
        std::wcout << L"Game window not seen yet - applying patches anyway.\n";
    }

    uint64_t moduleBase = 0;
    if (!mainModuleBase(processInfo.hProcess, pid, kGameExeName, moduleBase)) {
        statusErr();
        std::wcout << L"Could not find the main module in the process.\n";
        CloseHandle(processInfo.hThread);
        CloseHandle(processInfo.hProcess);
        return 5;
    }

    std::wcout << L"\n  Patching process memory";
    color(kDim);
    std::wcout << L" (base 0x" << std::hex << moduleBase << std::dec << L")";
    resetColor();
    std::wcout << L"\n";
    for (const auto& patch : patches) {
        if (!applyPatch(processInfo.hProcess, moduleBase, patch, error)) {
            statusErr();
            std::wcout << patch.description << L": " << error << L"\n";
            std::wcout << L"\n";
            statusErr();
            std::wcout << L"Memory patch failed.\n";
            CloseHandle(processInfo.hThread);
            CloseHandle(processInfo.hProcess);
            return 6;
        }
        statusOk();
        std::wcout << patch.description << L"\n";
    }

    CloseHandle(processInfo.hThread);
    CloseHandle(processInfo.hProcess);

    std::wcout << L"\n";
    printRule();
    color(kGreen);
    std::wcout << L"  ✓ READY";
    resetColor();
    std::wcout << L"  Game launched and patched in memory\n";
    printRule();
    std::wcout << L"\n"
                  L"  The game exe on disk was not modified.\n"
                  L"\n"
                  L"  1. Click AGREE on the disclaimer\n"
                  L"  2. Click AGREE on the Early Access notice\n"
                  L"  3. Wait for CONNECTING... to finish -> main menu\n";
    return 0;
}
