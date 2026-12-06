// Linux / SteamOS crash handler & diagnostics for the EU extension.
//
// Upstream src/crash_handler.cpp is Windows-only (empty stub on Linux), so
// faults in Steam Game Mode leave no trace at all. This replacement catches
// fatal signals (SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS) and unhandled C++
// exceptions, writing the signal, faulting address, symbol, and stack trace
// to both stderr and ~/.local/share/Thermic64Recomp/thermic64_crash.log.

#include "pw64/crash_handler.h"

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>

namespace {

char g_crash_log_path[512] = {};

void init_crash_log_path() {
    const char* xdg = std::getenv("XDG_DATA_HOME");
    const char* home = std::getenv("HOME");
    if (xdg != nullptr && *xdg != '\0') {
        std::snprintf(g_crash_log_path, sizeof(g_crash_log_path),
                      "%s/Thermic64Recomp/thermic64_crash.log", xdg);
    } else if (home != nullptr && *home != '\0') {
        std::snprintf(g_crash_log_path, sizeof(g_crash_log_path),
                      "%s/.local/share/Thermic64Recomp/thermic64_crash.log", home);
    } else {
        std::snprintf(g_crash_log_path, sizeof(g_crash_log_path), "thermic64_crash.log");
    }
}

int open_crash_log_fd() {
    if (g_crash_log_path[0] == '\0') {
        return -1;
    }
    return ::open(g_crash_log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
}

void write_str(int fd, const char* s) {
    if (fd >= 0 && s != nullptr) {
        ssize_t ignored = ::write(fd, s, std::strlen(s));
        (void)ignored;
    }
}

void write_both(int log_fd, const char* s) {
    write_str(STDERR_FILENO, s);
    write_str(log_fd, s);
}

const char* signal_name(int sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV (Segmentation fault)";
        case SIGABRT: return "SIGABRT (Abort)";
        case SIGFPE:  return "SIGFPE (Floating-point exception)";
        case SIGILL:  return "SIGILL (Illegal instruction)";
        case SIGBUS:  return "SIGBUS (Bus error)";
        default:      return "UNKNOWN SIGNAL";
    }
}

void dump_backtrace(int log_fd) {
    void* frames[48] = {};
    int n = ::backtrace(frames, 48);
    write_both(log_fd, "[pw64] backtrace:\n");
    ::backtrace_symbols_fd(frames, n, STDERR_FILENO);
    if (log_fd >= 0) {
        ::backtrace_symbols_fd(frames, n, log_fd);
    }
}

void on_fatal_signal(int sig, siginfo_t* info, void* uctx) {
    // Re-entrancy guard: avoid infinite loop if crashing inside handler.
    static volatile sig_atomic_t in_handler = 0;
    if (in_handler) {
        ::_exit(128 + sig);
    }
    in_handler = 1;

    int log_fd = open_crash_log_fd();
    char buf[512];

    write_both(log_fd, "\n[pw64] ==== LINUX CRASH ====\n");
    std::snprintf(buf, sizeof(buf), "[pw64] signal %d: %s\n", sig, signal_name(sig));
    write_both(log_fd, buf);

    if (info != nullptr) {
        std::snprintf(buf, sizeof(buf), "[pw64] fault addr = %p, si_code = %d\n",
                      info->si_addr, info->si_code);
        write_both(log_fd, buf);
    }

#if defined(__x86_64__)
    if (uctx != nullptr) {
        const auto* uc = static_cast<const ucontext_t*>(uctx);
        void* rip = reinterpret_cast<void*>(uc->uc_mcontext.gregs[REG_RIP]);
        void* rsp = reinterpret_cast<void*>(uc->uc_mcontext.gregs[REG_RSP]);
        std::snprintf(buf, sizeof(buf), "[pw64] rip = %p, rsp = %p\n", rip, rsp);
        write_both(log_fd, buf);

        Dl_info dl{};
        if (::dladdr(rip, &dl) != 0) {
            const uintptr_t off = dl.dli_saddr
                ? reinterpret_cast<uintptr_t>(rip) - reinterpret_cast<uintptr_t>(dl.dli_saddr)
                : reinterpret_cast<uintptr_t>(rip) - reinterpret_cast<uintptr_t>(dl.dli_fbase);
            std::snprintf(buf, sizeof(buf), "[pw64] in %s (%s + 0x%lx)\n",
                          dl.dli_fname ? dl.dli_fname : "?",
                          dl.dli_sname ? dl.dli_sname : "<no symbol>",
                          static_cast<unsigned long>(off));
            write_both(log_fd, buf);
        }
    }
#else
    (void)uctx;
#endif

    dump_backtrace(log_fd);
    write_both(log_fd, "[pw64] =====================\n");

    if (log_fd >= 0) {
        ::close(log_fd);
    }

    // Re-raise with default handler so exit status reflects the signal.
    std::signal(sig, SIG_DFL);
    ::raise(sig);
    ::_exit(128 + sig);
}

void on_terminate() {
    int log_fd = open_crash_log_fd();
    char buf[512];
    write_both(log_fd, "\n[pw64] ==== UNHANDLED C++ EXCEPTION ====\n");
    if (std::current_exception()) {
        try {
            std::rethrow_exception(std::current_exception());
        } catch (const std::exception& e) {
            std::snprintf(buf, sizeof(buf), "[pw64] what(): %s\n", e.what());
            write_both(log_fd, buf);
        } catch (...) {
            write_both(log_fd, "[pw64] non-std::exception thrown\n");
        }
    } else {
        write_both(log_fd, "[pw64] std::terminate called with no active exception\n");
    }
    dump_backtrace(log_fd);
    write_both(log_fd, "[pw64] =================================\n");
    if (log_fd >= 0) {
        ::close(log_fd);
    }
    std::_Exit(134);
}

}  // namespace

namespace pw64 {

void install_crash_handler() {
    init_crash_log_path();

    struct sigaction sa{};
    sa.sa_sigaction = on_fatal_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;

    const int sigs[] = { SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS };
    for (int s : sigs) {
        ::sigaction(s, &sa, nullptr);
    }

    std::set_terminate(on_terminate);
}

void watch_for_hang(const char*, int) {}
void watch_done() {}

}  // namespace pw64

extern "C" void pw64_report_lookup_miss(unsigned int addr, void* return_address) {
    int log_fd = open_crash_log_fd();
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "\n[pw64] ==== LOOKUP MISS ==== no function at 0x%08X (caller %p)\n",
                  addr, return_address);
    write_both(log_fd, buf);
    dump_backtrace(log_fd);
    if (log_fd >= 0) {
        ::close(log_fd);
    }
}
