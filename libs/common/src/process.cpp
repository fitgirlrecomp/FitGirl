#include <harness/fd.hpp>
#include <harness/process.hpp>

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <format>
#include <vector>

namespace harness::process {

namespace {

class FileActions {
public:
    // fa_ is declared before ok_, so it is initialized first.
    FileActions() noexcept : ok_(::posix_spawn_file_actions_init(&fa_) == 0) {}
    FileActions(const FileActions&) = delete;
    FileActions& operator=(const FileActions&) = delete;
    FileActions(FileActions&&) = delete;
    FileActions& operator=(FileActions&&) = delete;
    ~FileActions() {
        if (ok_) {
            ::posix_spawn_file_actions_destroy(&fa_);
        }
    }
    [[nodiscard]] bool ok() const noexcept { return ok_; }
    posix_spawn_file_actions_t* get() noexcept { return &fa_; }

private:
    posix_spawn_file_actions_t fa_{};
    bool ok_ = false;
};

// Reaps the child; returns its exit code (128 + signal if signalled), or -1 on failure.
int reap(pid_t pid) {
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return -1;
}

int kill_and_reap(pid_t pid) {
    ::kill(pid, SIGKILL);
    return reap(pid);
}

} // namespace

Result<Output> run_capture(std::span<const std::string> argv, std::chrono::milliseconds timeout,
                           std::size_t max_bytes) {
    if (argv.empty()) {
        return fail("run_capture: empty argv");
    }
    std::array<int, 2> fds{-1, -1};
    if (::pipe2(fds.data(), O_CLOEXEC) != 0) {
        const int err = errno;
        return fail_errno("pipe2", err);
    }
    UniqueFd read_end(fds[0]);
    UniqueFd write_end(fds[1]);

    FileActions fa;
    if (!fa.ok() ||
        ::posix_spawn_file_actions_addopen(fa.get(), 0, "/dev/null", O_RDONLY, 0) != 0 ||
        ::posix_spawn_file_actions_adddup2(fa.get(), write_end.get(), 1) != 0 ||
        ::posix_spawn_file_actions_addopen(fa.get(), 2, "/dev/null", O_WRONLY, 0) != 0) {
        return fail("run_capture: posix_spawn_file_actions setup failed");
    }

    std::vector<std::string> args(argv.begin(), argv.end());
    std::vector<char*> cargv;
    cargv.reserve(args.size() + 1);
    for (auto& a : args) {
        cargv.push_back(a.data());
    }
    cargv.push_back(nullptr);

    // Minimal child environment (CLAUDE.md rule 5): never forward the parent's environ.
    // getenv is MT-unsafe only against concurrent setenv/putenv; the harness never modifies
    // its environment.
    const char* path = std::getenv("PATH"); // NOLINT(concurrency-mt-unsafe)
    std::array<std::string, 2> env_strings{
        std::string("PATH=") + (path != nullptr ? path : "/usr/local/bin:/usr/bin:/bin"),
        "LC_ALL=C"};
    std::array<char*, 3> cenv{env_strings[0].data(), env_strings[1].data(), nullptr};

    pid_t pid = 0;
    const int rc = ::posix_spawnp(&pid, cargv[0], fa.get(), nullptr, cargv.data(), cenv.data());
    write_end.reset();
    if (rc != 0) {
        return fail_errno(std::format("spawn {}", args[0]), rc);
    }

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    Output result;
    std::array<char, 4096> buf{};
    bool too_big = false;
    for (;;) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            kill_and_reap(pid);
            return fail(
                std::format("{}: timed out after {} ms (killed)", args[0], timeout.count()));
        }
        pollfd pfd{.fd = read_end.get(), .events = POLLIN, .revents = 0};
        const int pr = ::poll(&pfd, 1, static_cast<int>(remaining.count()));
        if (pr < 0) {
            const int err = errno;
            if (err == EINTR) {
                continue;
            }
            kill_and_reap(pid);
            return fail_errno(std::format("{}: poll pipe", args[0]), err);
        }
        if (pr == 0) {
            continue; // deadline check at the top of the loop
        }
        const ssize_t n = ::read(read_end.get(), buf.data(), buf.size());
        if (n < 0) {
            const int err = errno;
            if (err == EINTR || err == EAGAIN) {
                continue;
            }
            kill_and_reap(pid);
            return fail_errno(std::format("{}: read pipe", args[0]), err);
        }
        if (n == 0) {
            break;
        }
        if (!too_big) {
            result.out.append(buf.data(), static_cast<std::size_t>(n));
            too_big = result.out.size() > max_bytes;
        }
    }
    read_end.reset();

    result.exit_code = reap(pid);
    if (result.exit_code < 0) {
        return fail(std::format("{}: waitpid failed", args[0]));
    }
    if (too_big) {
        return fail(std::format("{}: output larger than {} bytes", args[0], max_bytes));
    }
    return result;
}

} // namespace harness::process
