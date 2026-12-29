/* Between guest/inet (in apps) and guest/netd: one question per connection, over a socket that init makes. */
#pragma once
#define DBX_INET_SOCKET "/dev/socket/droidbox_inet"
#define DBX_INET_NAME "droidbox_inet"
struct dbx_inet {
    int open;                   /* 1: make a socket and send it; 0: the one that comes along becomes root's */
    int domain, type, protocol;
};
struct dbx_inet_answer { int error; };
