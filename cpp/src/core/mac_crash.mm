// Everything the handler runs is async-signal-safe: what it needs is prepared when it is installed.
#include "core/mac_system.h"
#include <QFile>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <unistd.h>

namespace jietuba::mac {
namespace {
struct Image {
    uintptr_t base, end;
    char name[64];
};
constexpr int MAX_IMAGES = 2048;
Image images[MAX_IMAGES];
std::atomic<int> image_count{0};
int log_fd = -1;
// Addresses in saved frames may carry pointer authentication bits above the address space.
constexpr uintptr_t ADDRESS_MASK = 0x00007FFFFFFFFFFF;

// Also called for every image loaded later.
void add_image(const struct mach_header *header, intptr_t) {
    const int index = image_count.load();
    Dl_info info;
    if (index >= MAX_IMAGES || header->magic != MH_MAGIC_64 || !dladdr(header, &info) || !info.dli_fname) return;
    uint64_t size = 0;
    auto *command = reinterpret_cast<const load_command *>(reinterpret_cast<const mach_header_64 *>(header) + 1);
    for (uint32_t i = 0; i < header->ncmds; ++i) {
        if (command->cmd == LC_SEGMENT_64) {
            const auto *segment = reinterpret_cast<const segment_command_64 *>(command);
            if (std::strcmp(segment->segname, "__TEXT") == 0) size = segment->vmsize;
        }
        command = reinterpret_cast<const load_command *>(reinterpret_cast<const char *>(command) + command->cmdsize);
    }
    Image &image = images[index];
    image.base = reinterpret_cast<uintptr_t>(header);
    image.end = image.base + size;
    const char *slash = std::strrchr(info.dli_fname, '/');
    strlcpy(image.name, slash ? slash + 1 : info.dli_fname, sizeof(image.name));
    image_count.store(index + 1);
}

struct Line {
    char text[192];
    size_t length = 0;
    void add(const char *s) {
        while (*s && length < sizeof(text) - 1) text[length++] = *s++;
    }
    void number(uint64_t value, unsigned base) {
        char digits[24];
        int count = 0;
        do {
            digits[count++] = "0123456789abcdef"[value % base];
            value /= base;
        } while (value);
        if (base == 16) add("0x");
        while (count && length < sizeof(text) - 1) text[length++] = digits[--count];
    }
    void write_out() {
        text[length++] = '\n';
        for (const int fd : {log_fd, STDERR_FILENO})
            if (fd >= 0) (void)!write(fd, text, length);
        length = 0;
    }
};

void write_frame(uintptr_t address) {
    Line line;
    line.add("  ");
    line.number(address, 16);
    const int count = image_count.load();
    for (int i = 0; i < count; ++i) {
        if (address < images[i].base || address >= images[i].end) continue;
        line.add(" ");
        line.add(images[i].name);
        line.add("+");
        line.number(address - images[i].base, 16);
        break;
    }
    line.write_out();
}

const char *signal_name(int number) {
    switch (number) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    case SIGABRT: return "SIGABRT";
    case SIGTRAP: return "SIGTRAP";
    }
    return "signal";
}

// The frame pointer chain, followed only inside the crashed thread's stack.
void write_stack(const ucontext_t *context) {
    uintptr_t pc = 0, lr = 0, fp = 0;
#if defined(__arm64__)
    pc = arm_thread_state64_get_pc(context->uc_mcontext->__ss);
    lr = arm_thread_state64_get_lr(context->uc_mcontext->__ss);
    fp = arm_thread_state64_get_fp(context->uc_mcontext->__ss);
#elif defined(__x86_64__)
    pc = context->uc_mcontext->__ss.__rip;
    fp = context->uc_mcontext->__ss.__rbp;
#endif
    pc &= ADDRESS_MASK;
    lr &= ADDRESS_MASK;
    write_frame(pc);
    const auto top = reinterpret_cast<uintptr_t>(pthread_get_stackaddr_np(pthread_self()));
    const uintptr_t bottom = top - pthread_get_stacksize_np(pthread_self());
    const auto readable = [&](uintptr_t frame) { return frame >= bottom && frame + 16 <= top && frame % 8 == 0; };
    // A function that made no frame of its own has its caller only in the link register.
    if (lr && (!readable(fp) || (reinterpret_cast<const uintptr_t *>(fp)[1] & ADDRESS_MASK) != lr)) write_frame(lr);
    for (int depth = 0; depth < 64 && readable(fp); ++depth) {
        const auto *frame = reinterpret_cast<const uintptr_t *>(fp);
        const uintptr_t back = frame[1] & ADDRESS_MASK;
        if (!back) break;
        write_frame(back);
        if (frame[0] <= fp) break;
        fp = frame[0];
    }
}

void handle(int number, siginfo_t *info, void *context) {
    // Set back first: a fault in here ends the process instead of coming back.
    signal(number, SIG_DFL);
    Line line;
    line.add("macOS fatal signal: ");
    line.add(signal_name(number));
    line.add(" (");
    line.number(static_cast<uint64_t>(number), 10);
    line.add(") at ");
    line.number(reinterpret_cast<uintptr_t>(info->si_addr), 16);
    line.add(", thread ");
    uint64_t thread = 0;
    pthread_threadid_np(nullptr, &thread);
    line.number(thread, 10);
    char name[64] = {};
    if (pthread_main_np()) line.add(" (main)");
    else if (pthread_getname_np(pthread_self(), name, sizeof(name)) == 0 && name[0]) {
        line.add(" (");
        line.add(name);
        line.add(")");
    }
    line.write_out();
    line.add("Native stack (most recent call first):");
    line.write_out();
    write_stack(static_cast<const ucontext_t *>(context));
    // Returning runs the faulting instruction again, so the system reports the crash as it happened.
    // A signal that was sent rather than caused by an instruction has to be sent again.
    if (number == SIGABRT || info->si_code <= 0 || info->si_code == SI_USER) raise(number);
}
}

void install_signal_handlers(const QString &log_file) {
    if (log_fd >= 0) return;
    log_fd = open(QFile::encodeName(log_file).constData(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    _dyld_register_func_for_add_image(&add_image);
    // For a main thread that ran out of stack.
    static char alternate[SIGSTKSZ * 2];
    stack_t stack = {};
    stack.ss_sp = alternate;
    stack.ss_size = sizeof(alternate);
    sigaltstack(&stack, nullptr);
    struct sigaction action = {};
    action.sa_sigaction = &handle;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    for (const int number : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP}) sigaction(number, &action, nullptr);
}
}
