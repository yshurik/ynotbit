#include <appbox/sandbox.h>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <mutex>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <vector>

#ifndef __NR_io_uring_setup
#define __NR_io_uring_setup 425
#endif
#ifndef __NR_io_uring_enter
#define __NR_io_uring_enter 426
#endif
#ifndef __NR_io_uring_register
#define __NR_io_uring_register 427
#endif

namespace appbox {
namespace {
std::mutex gStatusMu;
SandboxStatus gStatus;

#if defined(__x86_64__)
constexpr uint32_t kExpectedAuditArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
constexpr uint32_t kExpectedAuditArch = AUDIT_ARCH_AARCH64;
#elif defined(__i386__)
constexpr uint32_t kExpectedAuditArch = AUDIT_ARCH_I386;
#elif defined(__arm__)
constexpr uint32_t kExpectedAuditArch = AUDIT_ARCH_ARM;
#elif defined(__riscv) && (__riscv_xlen == 64)
constexpr uint32_t kExpectedAuditArch = AUDIT_ARCH_RISCV64;
#else
constexpr uint32_t kExpectedAuditArch = 0;
#endif

std::vector<uint32_t> blockedSyscalls() {
    std::vector<uint32_t> list;
#ifdef __NR_socket
    list.push_back(uint32_t(__NR_socket));
#endif
#ifdef __NR_socketpair
    list.push_back(uint32_t(__NR_socketpair));
#endif
#ifdef __NR_connect
    list.push_back(uint32_t(__NR_connect));
#endif
#ifdef __NR_bind
    list.push_back(uint32_t(__NR_bind));
#endif
#ifdef __NR_listen
    list.push_back(uint32_t(__NR_listen));
#endif
#ifdef __NR_accept
    list.push_back(uint32_t(__NR_accept));
#endif
#ifdef __NR_accept4
    list.push_back(uint32_t(__NR_accept4));
#endif
#ifdef __NR_sendto
    list.push_back(uint32_t(__NR_sendto));
#endif
#ifdef __NR_sendmsg
    list.push_back(uint32_t(__NR_sendmsg));
#endif
#ifdef __NR_sendmmsg
    list.push_back(uint32_t(__NR_sendmmsg));
#endif
#ifdef __NR_recvfrom
    list.push_back(uint32_t(__NR_recvfrom));
#endif
#ifdef __NR_recvmsg
    list.push_back(uint32_t(__NR_recvmsg));
#endif
#ifdef __NR_recvmmsg
    list.push_back(uint32_t(__NR_recvmmsg));
#endif
#ifdef __NR_socketcall
    list.push_back(uint32_t(__NR_socketcall));
#endif
    // Block io_uring so a compromised engine cannot open sockets via an io_uring ring.
    list.push_back(uint32_t(__NR_io_uring_setup));
    list.push_back(uint32_t(__NR_io_uring_enter));
    list.push_back(uint32_t(__NR_io_uring_register));
#ifdef __NR_execve
    list.push_back(uint32_t(__NR_execve));
#endif
#ifdef __NR_execveat
    list.push_back(uint32_t(__NR_execveat));
#endif
    return list;
}
} // namespace

bool enterSandbox(std::string &error) {
    std::lock_guard<std::mutex> lock(gStatusMu);
    if (gStatus.active)
        return true;

    if (kExpectedAuditArch == 0) {
        error = "Unsupported CPU architecture for Linux seccomp sandbox";
        gStatus = {false, "linux-seccomp", error};
        return false;
    }

    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        error = std::string("prctl(PR_SET_NO_NEW_PRIVS) failed: ") + std::strerror(errno);
        gStatus = {false, "linux-seccomp", error};
        return false;
    }

    constexpr uint32_t kDenyEperm = SECCOMP_RET_ERRNO | (uint32_t(EPERM) & SECCOMP_RET_DATA);
    std::vector<struct sock_filter> filter;
    // Reject mismatched syscall architectures (e.g., 32-bit compat syscalls on x86_64).
    filter.push_back(
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, uint32_t(offsetof(struct seccomp_data, arch))));
    filter.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, kExpectedAuditArch, 1, 0));
    filter.push_back(BPF_STMT(BPF_RET | BPF_K, kDenyEperm));

    // Load syscall number and deny every blocked syscall with EPERM.
    filter.push_back(
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, uint32_t(offsetof(struct seccomp_data, nr))));
    for (const uint32_t nr : blockedSyscalls()) {
        filter.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, nr, 0, 1));
        filter.push_back(BPF_STMT(BPF_RET | BPF_K, kDenyEperm));
    }
    filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));

    struct sock_fprog prog {};
    prog.len = static_cast<unsigned short>(filter.size());
    prog.filter = filter.data();

    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) != 0) {
        error = std::string("prctl(PR_SET_SECCOMP) failed: ") + std::strerror(errno);
        gStatus = {false, "linux-seccomp", error};
        return false;
    }

    gStatus = {true, "linux-seccomp", {}};
    error.clear();
    return true;
}

SandboxStatus sandboxStatus() {
    std::lock_guard<std::mutex> lock(gStatusMu);
    return gStatus;
}
} // namespace appbox
