// 只在 CI 的一次性机器上用：在登录窗口的会话里跑，替人输入密码登录第二个用户，沿途截屏。
#import <Cocoa/Cocoa.h>
#include <unistd.h>

static void key(CGKeyCode code) {
    for (int down = 1; down >= 0; --down) {
        CGEventRef e = CGEventCreateKeyboardEvent(NULL, code, down);
        CGEventPost(kCGHIDEventTap, e); CFRelease(e); usleep(40000);
    }
    usleep(60000);
}

int main(void) { @autoreleasepool {
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("in the login window: uid %d, may post events %d\n", getuid(), CGPreflightPostEventAccess());
    for (int i = 1; i <= 26; ++i) {
        sleep(1);
        if (i % 3 == 0 || i == 5) { char c[120]; snprintf(c, sizeof c, "screencapture -x /tmp/mini/lw_%02d.png", i); printf("%s -> %d\n", c, system(c)); }
        if (i == 4 || i == 13) { for (int k = 0; k < 4; ++k) key(0); key(36); printf("typed at %d\n", i); }
    }
    return 0;
} }
