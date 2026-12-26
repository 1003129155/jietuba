// 只在 CI 的一次性机器上用：把控制台切到另一个用户，让他真正登录一次。
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv) {
    void *login = dlopen("/System/Library/PrivateFrameworks/login.framework/Versions/Current/login", RTLD_NOW);
    if (!login) { printf("no login framework: %s\n", dlerror()); return 1; }
    int (*to_user)(uid_t) = dlsym(login, "SACSwitchToUserID");
    printf("SACSwitchToUserID %s\n", to_user ? "found" : "missing");
    if (!to_user || argc < 2) return 1;
    printf("switched: %d\n", to_user((uid_t)atoi(argv[1])));
    sleep(1);
    return 0;
}
