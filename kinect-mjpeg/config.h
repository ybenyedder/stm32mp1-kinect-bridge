#pragma once
#define HAVE_ASM_TYPES_H 1
#define HAVE_CLOCK_GETTIME 1
#define HAVE_EVENTFD 1
#define HAVE_LINUX_NETLINK_H 1
#define HAVE_POLL_H 1
#define HAVE_PTHREAD_CONDATTR_SETCLOCK 1
#define HAVE_PTHREAD_SETNAME_NP 1
#define HAVE_SYS_EVENTFD_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_TIMERFD_H 1
#define HAVE_TIMERFD 1
#define OS_LINUX 1
#define PLATFORM_POSIX 1
#define _GNU_SOURCE 1
#define DEFAULT_VISIBILITY __attribute__((visibility("default")))
#define PRINTF_FORMAT(a, b) __attribute__((__format__(__printf__, a, b)))
#define ENABLE_LOGGING 1
