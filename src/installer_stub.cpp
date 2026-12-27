#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

#pragma pack(push, 1)
struct PayloadFooter {
    uint64_t offset;
    uint64_t size;
    char magic[8];
};
#pragma pack(pop)

static constexpr char kMagic[8] = {'A', 'F', 'H', 'P', 'K', 'G', '0', '1'};
static constexpr wchar_t kAppName[] = L"AgentFlowHarness";
static constexpr wchar_t kAppVersion[] = L"v1.0.0";

std::wstring getKnownFolder(REFKNOWNFOLDERID rfid) {
    PWSTR raw = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(rfid, 0, nullptr, &raw)) && raw) {
        out = raw;
        CoTaskMemFree(raw);
    }
    return out;
}

std::wstring joinPath(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (a.back() == L'\\' || a.back() == L'/') return a + b;
    return a + L"\\" + b;
}

bool fileExists(const std::wstring& p) {
    const DWORD attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

bool createShortcut(const std::wstring& lnkPath,
                    const std::wstring& targetPath,
                    const std::wstring& workDir,
                    const std::wstring& description) {
    IShellLinkW* psl = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IShellLinkW, reinterpret_cast<void**>(&psl));
    if (FAILED(hr) || !psl) return false;

    psl->SetPath(targetPath.c_str());
    psl->SetWorkingDirectory(workDir.c_str());
    psl->SetDescription(description.c_str());
    psl->SetIconLocation(targetPath.c_str(), 0);

    IPersistFile* ppf = nullptr;
    hr = psl->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&ppf));
    bool ok = false;
    if (SUCCEEDED(hr) && ppf) {
        ok = SUCCEEDED(ppf->Save(lnkPath.c_str(), TRUE));
        ppf->Release();
    }
    psl->Release();
    return ok;
}

bool runHiddenProcess(std::wstring cmdLine, DWORD& exitCodeOut) {
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmdLine.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        exitCodeOut = GetLastError();
        return false;
    }

    const DWORD waitRes = WaitForSingleObject(pi.hProcess, 120000);
    if (waitRes != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        exitCodeOut = WAIT_TIMEOUT;
        return false;
    }
    GetExitCodeProcess(pi.hProcess, &exitCodeOut);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return exitCodeOut == 0;
}

bool isTargetLocked(const std::wstring& exePath) {
    if (!fileExists(exePath)) return false;
    HANDLE h = CreateFileW(exePath.c_str(), GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        return err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION || err == ERROR_ACCESS_DENIED;
    }
    CloseHandle(h);
    return false;
}

void showError(bool silent, const std::wstring& msg) {
    if (!silent) {
        MessageBoxW(nullptr, msg.c_str(), L"AgentFlowHarness 安装失败", MB_OK | MB_ICONERROR);
    }
}

bool extractPayloadToTemp(const std::wstring& selfPath, std::wstring& tmpZipOut, std::wstring& errOut) {
    HANDLE in = CreateFileW(selfPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (in == INVALID_HANDLE_VALUE) {
        errOut = L"无法读取安装包自身文件。";
        return false;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(in, &fileSize) || fileSize.QuadPart <= static_cast<LONGLONG>(sizeof(PayloadFooter))) {
        CloseHandle(in);
        errOut = L"安装包体积异常，缺少内嵌数据包。";
        return false;
    }

    LARGE_INTEGER footerPos{};
    footerPos.QuadPart = fileSize.QuadPart - static_cast<LONGLONG>(sizeof(PayloadFooter));
    PayloadFooter footer{};
    DWORD bytesRead = 0;
    if (!SetFilePointerEx(in, footerPos, nullptr, FILE_BEGIN) ||
        !ReadFile(in, &footer, sizeof(footer), &bytesRead, nullptr) ||
        bytesRead != sizeof(footer) ||
        std::memcmp(footer.magic, kMagic, sizeof(kMagic)) != 0 ||
        footer.size == 0 ||
        footer.offset + footer.size + sizeof(PayloadFooter) != static_cast<uint64_t>(fileSize.QuadPart)) {
        CloseHandle(in);
        errOut = L"安装包校验失败：内嵌程序包不完整或已损坏。";
        return false;
    }

    wchar_t tempDir[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tempDir) == 0) {
        CloseHandle(in);
        errOut = L"无法获取系统临时目录。";
        return false;
    }
    tmpZipOut = std::wstring(tempDir) + L"AgentFlowHarness_pkg_" + std::to_wstring(GetCurrentProcessId()) + L".zip";

    HANDLE out = CreateFileW(tmpZipOut.c_str(), GENERIC_WRITE, 0, nullptr,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (out == INVALID_HANDLE_VALUE) {
        CloseHandle(in);
        errOut = L"无法创建临时解压文件：" + tmpZipOut;
        return false;
    }

    LARGE_INTEGER startPos{};
    startPos.QuadPart = static_cast<LONGLONG>(footer.offset);
    if (!SetFilePointerEx(in, startPos, nullptr, FILE_BEGIN)) {
        CloseHandle(out);
        CloseHandle(in);
        DeleteFileW(tmpZipOut.c_str());
        errOut = L"无法定位内嵌数据包。";
        return false;
    }

    std::vector<char> buf(256 * 1024);
    uint64_t remaining = footer.size;
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>(remaining < buf.size() ? remaining : buf.size());
        DWORD got = 0;
        if (!ReadFile(in, buf.data(), chunk, &got, nullptr) || got == 0) {
            CloseHandle(out);
            CloseHandle(in);
            DeleteFileW(tmpZipOut.c_str());
            errOut = L"读取内嵌安装包数据时中断。";
            return false;
        }
        DWORD written = 0;
        if (!WriteFile(out, buf.data(), got, &written, nullptr) || written != got) {
            CloseHandle(out);
            CloseHandle(in);
            DeleteFileW(tmpZipOut.c_str());
            errOut = L"写入临时压缩包失败，请检查磁盘剩余空间。";
            return false;
        }
        remaining -= got;
    }

    CloseHandle(out);
    CloseHandle(in);
    return true;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    bool silent = false;
    bool noLaunch = false;
    bool noShortcuts = false;
    std::wstring installDir;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            const std::wstring arg = argv[i];
            if (arg == L"--silent" || arg == L"/S") {
                silent = true;
            } else if (arg == L"--no-launch") {
                noLaunch = true;
            } else if (arg == L"--no-shortcuts") {
                noShortcuts = true;
            } else if ((arg == L"--dir" || arg == L"-d") && i + 1 < argc) {
                installDir = argv[++i];
            }
        }
        LocalFree(argv);
    }

    if (installDir.empty()) {
        const std::wstring localAppData = getKnownFolder(FOLDERID_LocalAppData);
        if (localAppData.empty()) {
            showError(silent, L"无法定位 %LocalAppData% 目录。");
            return 2;
        }
        installDir = joinPath(localAppData, kAppName);
    }

    if (!silent) {
        const std::wstring prompt =
            std::wstring(L"即将安装 ") + kAppName + L" " + kAppVersion +
            L"（原生 C++20 桌面版）到：\n" + installDir +
            L"\n\n• 自动创建桌面与开始菜单快捷方式\n"
            L"• 覆盖升级时会完整保留现有 data 目录中的历史对话与智能体\n"
            L"• 无需管理员权限，安装完成后将自动启动\n\n"
            L"是否立即安装？";
        if (MessageBoxW(nullptr, prompt.c_str(), L"安装 AgentFlowHarness v1.0.0",
                        MB_YESNO | MB_ICONINFORMATION) != IDYES) {
            return 0;
        }
    }

    const std::wstring targetExe = joinPath(installDir, L"AgentFlowHarness.exe");
    while (isTargetLocked(targetExe)) {
        if (silent) {
            return 3;
        }
        const int res = MessageBoxW(
            nullptr,
            L"检测到 AgentFlowHarness.exe 正在运行，请先关闭程序后点击“重试”。",
            L"程序正在运行",
            MB_RETRYCANCEL | MB_ICONWARNING);
        if (res != IDRETRY) return 3;
    }

    wchar_t selfBuf[32768] = {};
    if (GetModuleFileNameW(nullptr, selfBuf, 32767) == 0) {
        showError(silent, L"无法获取安装包路径。");
        return 4;
    }

    std::wstring tmpZip;
    std::wstring err;
    if (!extractPayloadToTemp(selfBuf, tmpZip, err)) {
        showError(silent, err);
        return 5;
    }

    const int dirRes = SHCreateDirectoryExW(nullptr, installDir.c_str(), nullptr);
    if (dirRes != ERROR_SUCCESS && dirRes != ERROR_ALREADY_EXISTS && dirRes != ERROR_FILE_EXISTS) {
        DeleteFileW(tmpZip.c_str());
        showError(silent, L"无法创建安装目录：" + installDir);
        return 6;
    }

    wchar_t sysDir[MAX_PATH] = {};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    const std::wstring tarExe = joinPath(sysDir, L"tar.exe");

    DWORD exitCode = 0;
    bool extracted = false;
    if (fileExists(tarExe)) {
        std::wstring cmd = L"\"" + tarExe + L"\" -xf \"" + tmpZip + L"\" -C \"" + installDir + L"\"";
        extracted = runHiddenProcess(cmd, exitCode);
    }
    if (!extracted) {
        // Fallback to PowerShell Expand-Archive if tar.exe is unavailable
        std::wstring psCmd =
            L"powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -Command "
            L"\"Expand-Archive -LiteralPath '" + tmpZip + L"' -DestinationPath '" + installDir + L"' -Force\"";
        extracted = runHiddenProcess(psCmd, exitCode);
    }

    DeleteFileW(tmpZip.c_str());

    if (!extracted || !fileExists(targetExe)) {
        showError(silent, L"解压安装文件失败（错误码 " + std::to_wstring(exitCode) + L"）。");
        return 7;
    }

    if (!noShortcuts) {
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const std::wstring desc = L"AgentFlowHarness - Native Multi-Agent Desktop Harness";
        const std::wstring desktop = getKnownFolder(FOLDERID_Desktop);
        if (!desktop.empty()) {
            createShortcut(joinPath(desktop, L"AgentFlowHarness.lnk"), targetExe, installDir, desc);
        }
        const std::wstring startMenu = getKnownFolder(FOLDERID_Programs);
        if (!startMenu.empty()) {
            createShortcut(joinPath(startMenu, L"AgentFlowHarness.lnk"), targetExe, installDir, desc);
        }
        if (SUCCEEDED(comHr)) {
            CoUninitialize();
        }
    }

    if (!noLaunch) {
        ShellExecuteW(nullptr, L"open", targetExe.c_str(), nullptr, installDir.c_str(), SW_SHOWNORMAL);
    }

    return 0;
}
