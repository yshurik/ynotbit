#include <appbox/sandbox.h>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace appbox {
struct SandboxedChild::Impl {
    pid_t pid = -1;
    int stdinWrite = -1;
    int stdoutRead = -1;
    bool exited = false;
    int exitCode = 0;

    void closePipes() {
        if (stdinWrite >= 0) {
            ::close(stdinWrite);
            stdinWrite = -1;
        }
        if (stdoutRead >= 0) {
            ::close(stdoutRead);
            stdoutRead = -1;
        }
    }
};

SandboxedChild::SandboxedChild() : impl_(std::make_unique<Impl>()) {}

SandboxedChild::~SandboxedChild() {
    kill();
}

bool SandboxedChild::start(const std::string &exePath, const std::vector<std::string> &args,
                           bool /*sandboxed*/, std::string &error) {
    kill();
    int inPipe[2] = {-1, -1};
    int outPipe[2] = {-1, -1};
    if (::pipe(inPipe) != 0 || ::pipe(outPipe) != 0) {
        error = std::string("pipe() failed: ") + std::strerror(errno);
        if (inPipe[0] >= 0)
            ::close(inPipe[0]);
        if (inPipe[1] >= 0)
            ::close(inPipe[1]);
        if (outPipe[0] >= 0)
            ::close(outPipe[0]);
        if (outPipe[1] >= 0)
            ::close(outPipe[1]);
        return false;
    }

    std::vector<std::string> storage;
    storage.reserve(1 + args.size());
    storage.push_back(exePath);
    for (const auto &a : args)
        storage.push_back(a);
    std::vector<char *> argv;
    argv.reserve(storage.size() + 1);
    for (auto &s : storage)
        argv.push_back(s.data());
    argv.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) {
        error = std::string("fork() failed: ") + std::strerror(errno);
        ::close(inPipe[0]);
        ::close(inPipe[1]);
        ::close(outPipe[0]);
        ::close(outPipe[1]);
        return false;
    }
    if (pid == 0) {
        ::dup2(inPipe[0], STDIN_FILENO);
        ::dup2(outPipe[1], STDOUT_FILENO);
        ::close(inPipe[0]);
        ::close(inPipe[1]);
        ::close(outPipe[0]);
        ::close(outPipe[1]);
        ::execv(exePath.c_str(), argv.data());
        ::_exit(127);
    }

    ::close(inPipe[0]);
    ::close(outPipe[1]);
    impl_->pid = pid;
    impl_->stdinWrite = inPipe[1];
    impl_->stdoutRead = outPipe[0];
    impl_->exited = false;
    impl_->exitCode = 0;
    return true;
}

bool SandboxedChild::isRunning() const {
    if (impl_->pid <= 0 || impl_->exited)
        return false;
    int st = 0;
    const pid_t rc = ::waitpid(impl_->pid, &st, WNOHANG);
    if (rc == impl_->pid) {
        impl_->exited = true;
        impl_->exitCode = WIFEXITED(st) ? WEXITSTATUS(st) : 1;
        return false;
    }
    return rc == 0;
}

int64_t SandboxedChild::processId() const {
    return isRunning() ? int64_t(impl_->pid) : 0;
}

bool SandboxedChild::writeAll(const void *data, size_t len, int /*timeoutMs*/) {
    if (impl_->stdinWrite < 0)
        return false;
    const auto *p = static_cast<const uint8_t *>(data);
    size_t sent = 0;
    while (sent < len) {
        const ssize_t w = ::write(impl_->stdinWrite, p + sent, len - sent);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (w == 0)
            return false;
        sent += size_t(w);
    }
    return true;
}

bool SandboxedChild::readExact(void *buf, size_t len, int timeoutMs) {
    if (impl_->stdoutRead < 0)
        return false;
    auto *p = static_cast<uint8_t *>(buf);
    size_t got = 0;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, timeoutMs));
    while (got < len) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            return false;
        const int remain =
            int(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        struct pollfd pfd {};
        pfd.fd = impl_->stdoutRead;
        pfd.events = POLLIN;
        const int prc = ::poll(&pfd, 1, remain > 0 ? remain : 1);
        if (prc < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (prc == 0)
            return false;
        const ssize_t r = ::read(impl_->stdoutRead, p + got, len - got);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (r == 0)
            return false;
        got += size_t(r);
    }
    return true;
}

bool SandboxedChild::waitForExit(int timeoutMs, int *exitCodeOut) {
    if (impl_->pid <= 0)
        return true;
    if (impl_->exited) {
        if (exitCodeOut)
            *exitCodeOut = impl_->exitCode;
        return true;
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeoutMs));
    for (;;) {
        int st = 0;
        const pid_t rc = ::waitpid(impl_->pid, &st, WNOHANG);
        if (rc == impl_->pid) {
            impl_->exited = true;
            impl_->exitCode = WIFEXITED(st) ? WEXITSTATUS(st) : 1;
            if (exitCodeOut)
                *exitCodeOut = impl_->exitCode;
            return true;
        }
        if (rc < 0)
            return true;
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        ::usleep(5000);
    }
}

void SandboxedChild::closeStdin() {
    if (impl_->stdinWrite >= 0) {
        ::close(impl_->stdinWrite);
        impl_->stdinWrite = -1;
    }
}

void SandboxedChild::kill() {
    impl_->closePipes();
    if (impl_->pid > 0 && !impl_->exited) {
        ::kill(impl_->pid, SIGKILL);
        int st = 0;
        ::waitpid(impl_->pid, &st, 0);
        impl_->exited = true;
    }
    impl_->pid = -1;
}
} // namespace appbox
