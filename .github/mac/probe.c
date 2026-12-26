// 只在 CI 的一次性机器上用：按截图的大小分配、释放内存，看占用什么时候还给系统。不开优化编译，免得写入被省掉。
#include <libproc.h>
#include <mach/mach_time.h>
#include <malloc/malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MB (1024 * 1024)

static double footprint(void) {
    struct rusage_info_v4 info;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&info)) return -1;
    return info.ri_phys_footprint / (double)MB;
}

static double now_ms(void) {
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    return mach_absolute_time() * (double)base.numer / base.denom / 1e6;
}

static void line(const char *what) {
    printf("  %-32s %8.1f MB\n", what, footprint());
    fflush(stdout);
}

static void relief(void) {
    const double start = now_ms();
    const size_t released = malloc_zone_pressure_relief(NULL, 0);
    printf("  relief returned %.1f MB in %.3f ms\n", released / (double)MB, now_ms() - start);
    line("after relief");
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "none";
    const int quick = argc > 2;
    const char *cache = getenv("MallocLargeCache");
    printf("%s  MallocLargeCache=%s  zone=%s\n", mode, cache ? cache : "(unset)", malloc_get_zone_name(malloc_default_zone()));
    line("start");
    if (!strcmp(mode, "burst")) { // 9 块 32 MB 同时在用，再一起放掉
        char *blocks[9];
        for (int i = 0; i < 9; ++i) {
            blocks[i] = malloc(32 * MB);
            memset(blocks[i], i + 1, 32 * MB);
        }
        line("9 x 32 MB in use");
        for (int i = 0; i < 9; ++i) free(blocks[i]);
        line("freed");
        relief();
        sleep(quick ? 3 : 12);
        line(quick ? "3 s later" : "12 s later");
        if (!quick) sleep(20), line("32 s later");
    } else if (!strcmp(mode, "cycle")) { // 一块 32 MB 反复分配、写满、释放
        const double start = now_ms();
        for (int i = 0; i < 10; ++i) {
            char *block = malloc(32 * MB);
            memset(block, i + 1, 32 * MB);
            free(block);
        }
        printf("  each cycle %.1f ms\n", (now_ms() - start) / 10);
        line("after 10 cycles");
        relief();
    } else if (!strcmp(mode, "grow")) { // 从 2 MB 翻倍长到 32 MB 的缓冲，10 次
        for (int i = 0; i < 10; ++i) {
            size_t size = 2 * MB;
            char *buffer = malloc(size);
            memset(buffer, 1, size);
            while (size < 32 * MB) {
                buffer = realloc(buffer, size * 2);
                memset(buffer + size, 1, size);
                size *= 2;
            }
            free(buffer);
            if (i == 0) line("after 1 grown buffer");
        }
        line("after 10 grown buffers");
        relief();
    } else if (!strcmp(mode, "small")) { // 400 MB 的 4 KB 小块
        enum { COUNT = 100000 };
        char **blocks = malloc(COUNT * sizeof *blocks);
        for (int i = 0; i < COUNT; ++i) {
            blocks[i] = malloc(4096);
            memset(blocks[i], 1, 4096);
        }
        line("400 MB of 4 KB blocks in use");
        for (int i = 0; i < COUNT; ++i) free(blocks[i]);
        free(blocks);
        line("freed");
        relief();
        sleep(12);
        line("12 s later");
    }
    return 0;
}
