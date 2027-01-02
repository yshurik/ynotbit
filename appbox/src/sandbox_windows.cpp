#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef PSAPI_VERSION
#define PSAPI_VERSION 2
#endif
#include <aclapi.h>
#include <psapi.h>
#include <userenv.h>
#include <windows.h>

#include <algorithm>
#include <appbox/sandbox.h>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace appbox {
namespace {
std::mutex gStatusMu;
SandboxStatus gStatus;
std::mutex gAclMu;
std::set<std::wstring> gGrantedDirs;

constexpr wchar_t kAppContainerName[] = L"ynotbit.appbox";
constexpr wchar_t kAppContainerDisplay[] = L"ynotbit appbox";
constexpr wchar_t kAppContainerDesc[] = L"Isolated mini-app runner for ynotbit";

std::string winErrorMessage(DWORD code) {
    char *buf = nullptr;
    const DWORD flags =
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD len =
        FormatMessageA(flags, nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                       reinterpret_cast<LPSTR>(&buf), 0, nullptr);
    std::string out =
        (len > 0 && buf) ? std::string(buf, len) : ("Win32 error " + std::to_string(code));
    if (buf)
        LocalFree(buf);
    while (!out.empty() && (out.back() == '\r' || out.back() == '\n' || out.back() == ' '))
        out.pop_back();
    return out;
}

std::wstring utf8ToWide(const std::string &s) {
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring out(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
    return out;
}

std::wstring toLowerWide(std::wstring s) {
    for (wchar_t &c : s)
        c = wchar_t(std::towlower(c));
    return s;
}

std::wstring getEnvWide(const wchar_t *name) {
    const DWORD need = GetEnvironmentVariableW(name, nullptr, 0);
    if (need == 0)
        return {};
    std::wstring out(size_t(need), L'\0');
    const DWORD got = GetEnvironmentVariableW(name, out.data(), need);
    out.resize(got);
    return out;
}

bool startsWithCaseInsensitive(const std::wstring &path, const std::wstring &prefix) {
    if (prefix.empty() || path.size() < prefix.size())
        return false;
    return toLowerWide(path.substr(0, prefix.size())) == toLowerWide(prefix);
}

bool isSystemDirWithDefaultAppPackageAccess(const std::wstring &dir) {
    for (const wchar_t *env : {L"SystemRoot", L"ProgramFiles", L"ProgramFiles(x86)"}) {
        const std::wstring base = getEnvWide(env);
        if (!base.empty() && startsWithCaseInsensitive(dir, base))
            return true;
    }
    return false;
}

void grantDirReadExecute(PSID sid, const std::wstring &dir) {
    if (dir.empty() || isSystemDirWithDefaultAppPackageAccess(dir))
        return;
    const std::wstring norm = toLowerWide(dir);
    {
        std::lock_guard<std::mutex> lock(gAclMu);
        if (gGrantedDirs.count(norm))
            return;
    }

    std::wstring mutableDir = dir;
    PACL oldDacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    const DWORD rcGet =
        GetNamedSecurityInfoW(mutableDir.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                              nullptr, &oldDacl, nullptr, &sd);
    if (rcGet != ERROR_SUCCESS)
        return;

    EXPLICIT_ACCESS_W ea{};
    ea.grfAccessPermissions = FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
    ea.grfAccessMode = GRANT_ACCESS;
    ea.grfInheritance = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;
    BuildTrusteeWithSidW(&ea.Trustee, sid);

    PACL newDacl = nullptr;
    if (SetEntriesInAclW(1, &ea, oldDacl, &newDacl) == ERROR_SUCCESS && newDacl) {
        // Ignore access denied on read-only system locations; only mark cached on success.
        if (SetNamedSecurityInfoW(mutableDir.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                  nullptr, nullptr, newDacl, nullptr) == ERROR_SUCCESS) {
            std::lock_guard<std::mutex> lock(gAclMu);
            gGrantedDirs.insert(norm);
        }
        LocalFree(newDacl);
    }
    if (sd)
        LocalFree(sd);
}

void ensureAppContainerRuntimeAccess(PSID sid, const std::wstring &exePath) {
    std::set<std::wstring> dirs;
    std::error_code ec;
    const auto absExe = std::filesystem::absolute(std::filesystem::path(exePath), ec);
    const auto exeDir = (ec ? std::filesystem::path(exePath) : absExe).parent_path().wstring();
    if (!exeDir.empty())
        dirs.insert(exeDir);

    // Include directories of DLLs loaded in the parent process (e.g., Qt / vcpkg in dev & CI).
    HMODULE mods[256];
    DWORD needed = 0;
    if (EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed)) {
        const size_t count = std::min<size_t>(needed / sizeof(HMODULE), 256);
        wchar_t pathBuf[MAX_PATH * 4];
        for (size_t i = 0; i < count; ++i) {
            const DWORD len = GetModuleFileNameExW(GetCurrentProcess(), mods[i], pathBuf,
                                                   DWORD(sizeof(pathBuf) / sizeof(pathBuf[0])));
            if (len > 0) {
                const auto d =
                    std::filesystem::path(std::wstring(pathBuf, len)).parent_path().wstring();
                if (!d.empty())
                    dirs.insert(d);
            }
        }
    }

    // Also inspect PATH entries carrying Qt/vcpkg runtime DLLs when launched from a minimal test
    // binary that itself doesn't link every DLL of ynotbit.exe.
    const std::wstring pathEnv = getEnvWide(L"PATH");
    size_t pos = 0;
    while (pos <= pathEnv.size()) {
        const size_t sep = pathEnv.find(L';', pos);
        std::wstring entry =
            (sep == std::wstring::npos) ? pathEnv.substr(pos) : pathEnv.substr(pos, sep - pos);
        while (!entry.empty() && (entry.back() == L'\\' || entry.back() == L'/'))
            entry.pop_back();
        if (!entry.empty() && !isSystemDirWithDefaultAppPackageAccess(entry)) {
            const std::filesystem::path p(entry);
            if (std::filesystem::exists(p / L"Qt6Core.dll", ec) ||
                std::filesystem::exists(p / L"libcrypto-3-x64.dll", ec) ||
                std::filesystem::exists(p / L"libsodium.dll", ec) ||
                std::filesystem::exists(p / L"sqlcipher.dll", ec)) {
                dirs.insert(entry);
            }
        }
        if (sep == std::wstring::npos)
            break;
        pos = sep + 1;
    }

    for (const auto &d : dirs)
        grantDirReadExecute(sid, d);
}

bool ensureAppContainerSid(PSID *sidOut, std::string &error) {
    *sidOut = nullptr;
    HRESULT hr = CreateAppContainerProfile(kAppContainerName, kAppContainerDisplay,
                                           kAppContainerDesc, nullptr, 0, sidOut);
    if (hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) {
        hr = DeriveAppContainerSidFromAppContainerName(kAppContainerName, sidOut);
    }
    if (FAILED(hr) || !*sidOut) {
        error = "Failed to initialize Windows AppContainer profile (HRESULT " +
                std::to_string(long(hr)) + ")";
        return false;
    }
    return true;
}

std::wstring quoteWinArg(const std::wstring &arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos)
        return arg;
    std::wstring out = L"\"";
    for (auto it = arg.begin();; ++it) {
        size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            out.append(backslashes * 2, L'\\');
            break;
        } else if (*it == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(*it);
        }
    }
    out.push_back(L'"');
    return out;
}
} // namespace

bool enterSandbox(std::string &error) {
    std::lock_guard<std::mutex> lock(gStatusMu);
    if (gStatus.active)
        return true;

    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        error = "OpenProcessToken failed: " + winErrorMessage(GetLastError());
        gStatus = {false, "windows-appcontainer", error};
        return false;
    }

    DWORD isAppContainer = 0;
    DWORD len = 0;
    const BOOL okAc = GetTokenInformation(token, TokenIsAppContainer, &isAppContainer,
                                          sizeof(isAppContainer), &len);
    if (!okAc || isAppContainer == 0) {
        CloseHandle(token);
        error = "Process is not running inside a Windows AppContainer";
        gStatus = {false, "windows-appcontainer", error};
        return false;
    }

    DWORD capLen = 0;
    GetTokenInformation(token, TokenCapabilities, nullptr, 0, &capLen);
    if (capLen > 0) {
        std::vector<uint8_t> buf(capLen);
        if (GetTokenInformation(token, TokenCapabilities, buf.data(), capLen, &capLen)) {
            const auto *groups = reinterpret_cast<const TOKEN_GROUPS *>(buf.data());
            if (groups->GroupCount > 0) {
                CloseHandle(token);
                error = "Windows AppContainer must have zero capabilities";
                gStatus = {false, "windows-appcontainer", error};
                return false;
            }
        }
    }
    CloseHandle(token);

    gStatus = {true, "windows-appcontainer", {}};
    error.clear();
    return true;
}

SandboxStatus sandboxStatus() {
    std::lock_guard<std::mutex> lock(gStatusMu);
    return gStatus;
}

struct SandboxedChild::Impl {
    HANDLE process = nullptr;
    HANDLE stdinWrite = nullptr;
    HANDLE stdoutRead = nullptr;
    DWORD pid = 0;

    void closeHandles() {
        if (stdinWrite) {
            CloseHandle(stdinWrite);
            stdinWrite = nullptr;
        }
        if (stdoutRead) {
            CloseHandle(stdoutRead);
            stdoutRead = nullptr;
        }
        if (process) {
            CloseHandle(process);
            process = nullptr;
        }
        pid = 0;
    }
};

SandboxedChild::SandboxedChild() : impl_(std::make_unique<Impl>()) {}

SandboxedChild::~SandboxedChild() {
    kill();
}

bool SandboxedChild::start(const std::string &exePath, const std::vector<std::string> &args,
                           bool sandboxed, std::string &error) {
    kill();
    const std::wstring exeW = utf8ToWide(exePath);
    if (exeW.empty()) {
        error = "Invalid appbox executable path";
        return false;
    }

    PSID appContainerSid = nullptr;
    if (sandboxed) {
        if (!ensureAppContainerSid(&appContainerSid, error))
            return false;
        ensureAppContainerRuntimeAccess(appContainerSid, exeW);
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE childStdinR = nullptr, parentStdinW = nullptr;
    HANDLE parentStdoutR = nullptr, childStdoutW = nullptr;
    HANDLE childStderrW = INVALID_HANDLE_VALUE;
    auto cleanup = [&] {
        if (childStdinR)
            CloseHandle(childStdinR);
        if (parentStdinW)
            CloseHandle(parentStdinW);
        if (parentStdoutR)
            CloseHandle(parentStdoutR);
        if (childStdoutW)
            CloseHandle(childStdoutW);
        if (childStderrW != INVALID_HANDLE_VALUE)
            CloseHandle(childStderrW);
        if (appContainerSid)
            FreeSid(appContainerSid);
    };

    if (!CreatePipe(&childStdinR, &parentStdinW, &sa, 0) ||
        !CreatePipe(&parentStdoutR, &childStdoutW, &sa, 0)) {
        error = "CreatePipe failed: " + winErrorMessage(GetLastError());
        cleanup();
        return false;
    }
    SetHandleInformation(parentStdinW, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(parentStdoutR, HANDLE_FLAG_INHERIT, 0);

    childStderrW = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    std::vector<HANDLE> inheritList{childStdinR, childStdoutW};
    if (childStderrW != INVALID_HANDLE_VALUE)
        inheritList.push_back(childStderrW);

    const DWORD attrCount = sandboxed ? 2 : 1;
    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, attrCount, 0, &attrSize);
    std::vector<uint8_t> attrBuf(attrSize);
    auto *attrList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
    if (!InitializeProcThreadAttributeList(attrList, attrCount, 0, &attrSize)) {
        error = "InitializeProcThreadAttributeList failed: " + winErrorMessage(GetLastError());
        cleanup();
        return false;
    }

    if (!UpdateProcThreadAttribute(attrList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   inheritList.data(), inheritList.size() * sizeof(HANDLE), nullptr,
                                   nullptr)) {
        error = "UpdateProcThreadAttribute(HANDLE_LIST) failed: " + winErrorMessage(GetLastError());
        DeleteProcThreadAttributeList(attrList);
        cleanup();
        return false;
    }

    SECURITY_CAPABILITIES caps{};
    if (sandboxed) {
        caps.AppContainerSid = appContainerSid;
        caps.Capabilities = nullptr;
        caps.CapabilityCount = 0;
        if (!UpdateProcThreadAttribute(attrList, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES,
                                       &caps, sizeof(caps), nullptr, nullptr)) {
            error = "UpdateProcThreadAttribute(SECURITY_CAPABILITIES) failed: " +
                    winErrorMessage(GetLastError());
            DeleteProcThreadAttributeList(attrList);
            cleanup();
            return false;
        }
    }

    std::wstring cmdLine = quoteWinArg(exeW);
    for (const auto &a : args) {
        cmdLine.push_back(L' ');
        cmdLine += quoteWinArg(utf8ToWide(a));
    }
    std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(STARTUPINFOEXW);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = childStdinR;
    si.StartupInfo.hStdOutput = childStdoutW;
    si.StartupInfo.hStdError =
        (childStderrW != INVALID_HANDLE_VALUE) ? childStderrW : GetStdHandle(STD_ERROR_HANDLE);
    si.lpAttributeList = attrList;

    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(exeW.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE,
                                   EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr,
                                   nullptr, &si.StartupInfo, &pi);
    const DWORD lastErr = ok ? 0 : GetLastError();
    DeleteProcThreadAttributeList(attrList);

    CloseHandle(childStdinR);
    childStdinR = nullptr;
    CloseHandle(childStdoutW);
    childStdoutW = nullptr;
    if (childStderrW != INVALID_HANDLE_VALUE) {
        CloseHandle(childStderrW);
        childStderrW = INVALID_HANDLE_VALUE;
    }
    if (appContainerSid) {
        FreeSid(appContainerSid);
        appContainerSid = nullptr;
    }

    if (!ok) {
        error = "CreateProcessW(AppContainer) failed: " + winErrorMessage(lastErr);
        CloseHandle(parentStdinW);
        CloseHandle(parentStdoutR);
        return false;
    }

    CloseHandle(pi.hThread);
    impl_->process = pi.hProcess;
    impl_->stdinWrite = parentStdinW;
    impl_->stdoutRead = parentStdoutR;
    impl_->pid = pi.dwProcessId;
    return true;
}

bool SandboxedChild::isRunning() const {
    if (!impl_->process)
        return false;
    return WaitForSingleObject(impl_->process, 0) == WAIT_TIMEOUT;
}

int64_t SandboxedChild::processId() const {
    return isRunning() ? int64_t(impl_->pid) : 0;
}

bool SandboxedChild::writeAll(const void *data, size_t len, int /*timeoutMs*/) {
    if (!impl_->stdinWrite)
        return false;
    const auto *p = static_cast<const uint8_t *>(data);
    size_t sent = 0;
    while (sent < len) {
        DWORD written = 0;
        const DWORD chunk = DWORD(std::min<size_t>(len - sent, 65536));
        if (!WriteFile(impl_->stdinWrite, p + sent, chunk, &written, nullptr) || written == 0)
            return false;
        sent += size_t(written);
    }
    return true;
}

bool SandboxedChild::readExact(void *buf, size_t len, int timeoutMs) {
    if (!impl_->stdoutRead)
        return false;
    auto *p = static_cast<uint8_t *>(buf);
    size_t got = 0;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, timeoutMs));
    while (got < len) {
        DWORD avail = 0;
        if (!PeekNamedPipe(impl_->stdoutRead, nullptr, 0, nullptr, &avail, nullptr))
            return false;
        if (avail > 0) {
            DWORD nRead = 0;
            const DWORD want = DWORD(std::min<size_t>(avail, len - got));
            if (!ReadFile(impl_->stdoutRead, p + got, want, &nRead, nullptr) || nRead == 0)
                return false;
            got += size_t(nRead);
            continue;
        }
        if (impl_->process && WaitForSingleObject(impl_->process, 0) == WAIT_OBJECT_0)
            return false;
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        Sleep(2);
    }
    return true;
}

bool SandboxedChild::waitForExit(int timeoutMs, int *exitCodeOut) {
    if (!impl_->process)
        return true;
    const DWORD wait = timeoutMs <= 0 ? 0 : DWORD(timeoutMs);
    if (WaitForSingleObject(impl_->process, wait) != WAIT_OBJECT_0)
        return false;
    if (exitCodeOut) {
        DWORD code = 0;
        GetExitCodeProcess(impl_->process, &code);
        *exitCodeOut = int(code);
    }
    return true;
}

void SandboxedChild::closeStdin() {
    if (impl_->stdinWrite) {
        CloseHandle(impl_->stdinWrite);
        impl_->stdinWrite = nullptr;
    }
}

void SandboxedChild::kill() {
    if (impl_->process) {
        if (WaitForSingleObject(impl_->process, 0) == WAIT_TIMEOUT) {
            TerminateProcess(impl_->process, 1);
            WaitForSingleObject(impl_->process, 1000);
        }
    }
    impl_->closeHandles();
}
} // namespace appbox
