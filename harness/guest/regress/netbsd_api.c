/*
 * Interfaces of the NetBSD API that OpenSSH uses: <endian.h>
 * (POSIX.1-2024), <net/if_tun.h> and the ifa_addrflags field of
 * getifaddrs(3).
 *
 * Root cause of the check: the headers were not installed, and struct
 * ifaddrs did not have ifa_addrflags, thus OpenSSH did not compile. The
 * routing messages of the network service do not give the flags of the
 * addresses: getifaddrs gets them with the SIOCGIFAFLAG_IN and
 * SIOCGIFAFLAG_IN6 ioctls.
 *
 * The check compares ifa_addrflags of each IPv4 and IPv6 address with
 * the result of the ioctl.
 */
#include <sys/ioctl.h>
#include <sys/socket.h>

#include <net/if.h>
#include <net/if_tun.h>
#include <netinet/in.h>
#include <netinet6/in6_var.h>

#include <endian.h>
#include <errno.h>
#include <ifaddrs.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void
fail(const char *what)
{
	printf("FAIL: %s (errno %d: %s)\n", what, errno, strerror(errno));
	failures++;
}

int
main(void)
{
	static const unsigned char be[4] = { 0x12, 0x34, 0x56, 0x78 };
	struct ifaddrs *ifap, *ifa;
	struct in6_ifreq ifr6;
	struct ifreq ifr;
	uint32_t v;
	int s4, s6, n4 = 0, n6 = 0;

	memcpy(&v, be, sizeof(v));
	if (be32toh(v) != 0x12345678 || htobe32(0x12345678) != v)
		fail("be32toh or htobe32 of <endian.h>");
	if (TUNSIFHEAD == 0)
		fail("TUNSIFHEAD of <net/if_tun.h>");

	if (getifaddrs(&ifap) != 0) {
		fail("getifaddrs");
		return 1;
	}
	s4 = socket(AF_INET, SOCK_DGRAM, 0);
	s6 = socket(AF_INET6, SOCK_DGRAM, 0);
	for (ifa = ifap; ifa != NULL; ifa = ifa->ifa_next) {
		if (ifa->ifa_addr == NULL)
			continue;
		if (ifa->ifa_addr->sa_family == AF_INET) {
			memset(&ifr, 0, sizeof(ifr));
			strlcpy(ifr.ifr_name, ifa->ifa_name,
			    sizeof(ifr.ifr_name));
			memcpy(&ifr.ifr_addr, ifa->ifa_addr,
			    sizeof(struct sockaddr_in));
			if (ioctl(s4, SIOCGIFAFLAG_IN, &ifr) != 0)
				fail("SIOCGIFAFLAG_IN");
			else if ((unsigned int)ifr.ifr_addrflags !=
			    ifa->ifa_addrflags) {
				printf("FAIL: %s: IPv4 ifa_addrflags 0x%x, "
				    "ioctl 0x%x\n", ifa->ifa_name,
				    ifa->ifa_addrflags, ifr.ifr_addrflags);
				failures++;
			}
			n4++;
		} else if (ifa->ifa_addr->sa_family == AF_INET6) {
			memset(&ifr6, 0, sizeof(ifr6));
			strlcpy(ifr6.ifr_name, ifa->ifa_name,
			    sizeof(ifr6.ifr_name));
			memcpy(&ifr6.ifr_addr, ifa->ifa_addr,
			    sizeof(struct sockaddr_in6));
			if (ioctl(s6, SIOCGIFAFLAG_IN6, &ifr6) != 0)
				fail("SIOCGIFAFLAG_IN6");
			else if ((unsigned int)ifr6.ifr_ifru.ifru_flags6 !=
			    ifa->ifa_addrflags) {
				printf("FAIL: %s: IPv6 ifa_addrflags 0x%x, "
				    "ioctl 0x%x\n", ifa->ifa_name,
				    ifa->ifa_addrflags,
				    ifr6.ifr_ifru.ifru_flags6);
				failures++;
			}
			n6++;
		}
	}
	freeifaddrs(ifap);
	if (n4 == 0 || n6 == 0) {
		printf("FAIL: %d IPv4 and %d IPv6 addresses (lo0 has both)\n",
		    n4, n6);
		failures++;
	}

	return failures != 0;
}
