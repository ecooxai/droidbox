// From Android's libnetd_client: what the RTSP player calls
#pragma once
#include <sys/types.h>
extern "C" int setNetworkForSocket(unsigned netId, int socketFd);
extern "C" int setNetworkForUser(uid_t uid, int socketFd);
extern "C" int protectFromVpn(int socketFd);
