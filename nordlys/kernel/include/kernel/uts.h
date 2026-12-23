// System identification (uname(2), /proc/sys/kernel/*).
#pragma once
#include <nstd/types.h>

struct Utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
};

extern Utsname g_uts;
// Release string reported to Linux programs (glibc checks the kernel version).
constexpr const char* LINUX_COMPAT_RELEASE = "6.8.0-nordlys";
