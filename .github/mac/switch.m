// 只在 CI 的一次性机器上用：把屏幕交给登录窗口（指定用户时直接到他的密码框）。
#import <Foundation/Foundation.h>
#include <dlfcn.h>

int main(int argc, char **argv) { @autoreleasepool {
    void *login = dlopen("/System/Library/PrivateFrameworks/login.framework/Versions/Current/login", RTLD_NOW);
    int (*user)(CFStringRef) = login ? dlsym(login, "SACSwitchToUser") : NULL;
    int (*window)(void) = login ? dlsym(login, "SACSwitchToLoginWindow") : NULL;
    printf("login framework %d, SACSwitchToUser %d, SACSwitchToLoginWindow %d\n", login != NULL, user != NULL, window != NULL);
    int result = -1;
    if (user && argc > 1) printf("to the user: %d\n", result = user((__bridge CFStringRef)@(argv[1])));
    if (result != 0 && window) printf("to the login window: %d\n", result = window());
    [NSThread sleepForTimeInterval:1];
    return result;
} }
