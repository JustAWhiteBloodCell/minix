/*
 * The interface list of the routing sysctl for the FreeBSD shim:
 * net.route.0.<af>.iflist and iflistl ({ CTL_NET, PF_ROUTE, 0, af,
 * NET_RT_IFLIST or NET_RT_IFLISTL, flags }). getifaddrs(3) uses it, and
 * getaddrinfo(3) with AI_ADDRCONFIG uses getifaddrs(3).
 *
 * The lwIP service gives the list in the NetBSD format. The shim changes
 * each message to the FreeBSD format: other headers, other message types,
 * the FreeBSD struct if_data, and the FreeBSD value of AF_INET6 in the
 * addresses. The other address families and the layout of the addresses
 * are the same. On both systems, each address takes its length rounded up
 * to 8 bytes.
 */
#include "shim.h"

#include <sys/socket.h>
#include <sys/sysctl.h>
#include <net/if.h>
#include <net/route.h>
#include <minix/callnr.h>
#include <minix/com.h>

#define FBSD_AF_INET6		28
#define FBSD_RTM_VERSION	5
#define FBSD_RTM_NEWADDR	0xc
#define FBSD_RTM_IFINFO		0xe
#define FBSD_NET_RT_IFLIST	3
#define FBSD_NET_RT_IFLISTL	5

/* struct if_data of FreeBSD 15 (152 bytes) */
struct fbsd_if_data {
	uint8_t type;
	uint8_t physical;
	uint8_t addrlen;
	uint8_t hdrlen;
	uint8_t link_state;
	uint8_t vhid;
	uint16_t datalen;
	uint32_t mtu;
	uint32_t metric;
	uint64_t baudrate;
	uint64_t ipackets, ierrors, opackets, oerrors, collisions;
	uint64_t ibytes, obytes, imcasts, omcasts, iqdrops, oqdrops;
	uint64_t noproto;
	uint64_t hwassist;
	uint64_t epoch;
	uint64_t lastchange[2];
};

/* The common start of the FreeBSD if_msghdr, if_msghdrl, ifa_msghdr and
 * ifa_msghdrl.
 */
struct fbsd_msghdr {
	uint16_t msglen;
	uint8_t version;
	uint8_t type;
	int32_t addrs;
	int32_t flags;
	uint16_t index;
	uint16_t spare1;
};

/* The sizes of the FreeBSD headers. The 'l' forms have a length and the
 * offset of struct if_data after the common start.
 */
#define IFM_SIZE	(sizeof(struct fbsd_msghdr) + sizeof(struct fbsd_if_data))
#define IFML_SIZE	(sizeof(struct fbsd_msghdr) + 8 + \
			    sizeof(struct fbsd_if_data))
#define IFAM_SIZE	(sizeof(struct fbsd_msghdr) + 4)
#define IFAML_SIZE	(sizeof(struct fbsd_msghdr) + 8 + \
			    sizeof(struct fbsd_if_data))

static void
put16(uint8_t *p, uint16_t v)
{
	memcpy(p, &v, sizeof(v));
}

static void
put32(uint8_t *p, int32_t v)
{
	memcpy(p, &v, sizeof(v));
}

static void
data_out(const struct if_data *in, struct fbsd_if_data *out)
{
	memset(out, 0, sizeof(*out));
	if (in == NULL)
		return;
	out->type = in->ifi_type;
	out->addrlen = in->ifi_addrlen;
	out->hdrlen = in->ifi_hdrlen;
	out->link_state = (uint8_t) in->ifi_link_state;
	out->datalen = sizeof(*out);
	out->mtu = (uint32_t) in->ifi_mtu;
	out->metric = (uint32_t) in->ifi_metric;
	out->baudrate = in->ifi_baudrate;
	out->ipackets = in->ifi_ipackets;
	out->ierrors = in->ifi_ierrors;
	out->opackets = in->ifi_opackets;
	out->oerrors = in->ifi_oerrors;
	out->collisions = in->ifi_collisions;
	out->ibytes = in->ifi_ibytes;
	out->obytes = in->ifi_obytes;
	out->imcasts = in->ifi_imcasts;
	out->omcasts = in->ifi_omcasts;
	out->iqdrops = in->ifi_iqdrops;
	out->noproto = in->ifi_noproto;
	out->lastchange[0] = (uint64_t) in->ifi_lastchange.tv_sec;
	out->lastchange[1] = (uint64_t) in->ifi_lastchange.tv_nsec / 1000;
}

/* Copy the addresses from 'in' (with 'len' bytes) to 'out', with the
 * FreeBSD value of AF_INET6. Return the size of the addresses in 'out'.
 * If 'out' is NULL, only find the size.
 */
static size_t
addrs_out(const uint8_t *in, size_t len, int addrs, uint8_t *out)
{
	size_t done = 0, size, i;
	int bit;

	for (bit = 0; bit < RTAX_MAX; bit++) {
		if (!(addrs & (1 << bit)))
			continue;
		if (done >= len)
			break;
		size = in[done] == 0 ? 8 : RT_ROUNDUP(in[done]);
		if (done + size > len)
			break;
		if (out != NULL) {
			for (i = 0; i < size; i++)
				out[i] = in[done + i];
			if (out[1] == AF_INET6)
				out[1] = FBSD_AF_INET6;
			out += size;
		}
		done += size;
	}
	return done;
}

/* Return the family of the address of index 'which' (RTAX_) in the
 * addresses 'in' (with 'len' bytes), or -1 if there is no such address.
 */
static int
addr_family(const uint8_t *in, size_t len, int addrs, int which)
{
	size_t done = 0;
	int bit;

	for (bit = 0; bit < RTAX_MAX && done + 2 <= len; bit++) {
		if (!(addrs & (1 << bit)))
			continue;
		if (bit == which)
			return in[done + 1];
		done += in[done] == 0 ? 8 : RT_ROUNDUP(in[done]);
	}
	return -1;
}

/* Change one NetBSD message to the FreeBSD format. Return the size of the
 * FreeBSD message, or 0 to skip the message. If 'out' is NULL, only find
 * the size.
 */
static size_t
msg_out(const uint8_t *in, int longform, uint8_t *out)
{
	const struct if_msghdr *ifm = (const void *) in;
	const struct ifa_msghdr *ifam = (const void *) in;
	struct fbsd_msghdr h;
	struct fbsd_if_data data;
	size_t hsize, asize;

	memset(&h, 0, sizeof(h));
	h.version = FBSD_RTM_VERSION;
	switch (ifm->ifm_type) {
	case RTM_IFINFO:
		hsize = longform ? IFML_SIZE : IFM_SIZE;
		asize = addrs_out(in + sizeof(*ifm), ifm->ifm_msglen -
		    sizeof(*ifm), ifm->ifm_addrs, NULL);
		if (out == NULL)
			return hsize + asize;
		h.type = FBSD_RTM_IFINFO;
		h.addrs = ifm->ifm_addrs;
		h.flags = ifm->ifm_flags;
		h.index = ifm->ifm_index;
		data_out(&ifm->ifm_data, &data);
		break;
	case RTM_NEWADDR:
		/* The link address is in the RTM_IFINFO message. FreeBSD
		 * has no RTM_NEWADDR message for it.
		 */
		if (addr_family(in + sizeof(*ifam), ifam->ifam_msglen -
		    sizeof(*ifam), ifam->ifam_addrs, RTAX_IFA) == AF_LINK)
			return 0;
		hsize = longform ? IFAML_SIZE : IFAM_SIZE;
		asize = addrs_out(in + sizeof(*ifam), ifam->ifam_msglen -
		    sizeof(*ifam), ifam->ifam_addrs, NULL);
		if (out == NULL)
			return hsize + asize;
		h.type = FBSD_RTM_NEWADDR;
		h.addrs = ifam->ifam_addrs;
		h.flags = ifam->ifam_flags;
		h.index = ifam->ifam_index;
		data_out(NULL, &data);
		break;
	default:
		return 0;
	}
	h.msglen = (uint16_t) (hsize + asize);
	memcpy(out, &h, sizeof(h));
	if (h.type == FBSD_RTM_IFINFO && !longform) {
		memcpy(out + sizeof(h), &data, sizeof(data));
	} else if (h.type == FBSD_RTM_NEWADDR && !longform) {
		put32(out + sizeof(h), ifam->ifam_metric);
	} else {
		/* ifm_len or ifam_len, ifm_data_off or ifam_data_off, and
		 * _spare2 or ifam_metric
		 */
		put16(out + sizeof(h), (uint16_t) hsize);
		put16(out + sizeof(h) + 2, sizeof(h) + 8);
		put32(out + sizeof(h) + 4, h.type == FBSD_RTM_NEWADDR ?
		    ifam->ifam_metric : 0);
		memcpy(out + sizeof(h) + 8, &data, sizeof(data));
	}
	(void) addrs_out(in + (h.type == FBSD_RTM_IFINFO ? sizeof(*ifm) :
	    sizeof(*ifam)), (h.type == FBSD_RTM_IFINFO ? ifm->ifm_msglen -
	    sizeof(*ifm) : ifam->ifam_msglen - sizeof(*ifam)), h.addrs,
	    out + hsize);
	return hsize + asize;
}

static int
mib_call(const int *name, void *oldp, size_t *oldlenp)
{
	message m;
	uint64_t res;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_mib_sysctl.oldp = (vir_bytes) oldp;
	m.m_lc_mib_sysctl.oldlen = *oldlenp;
	m.m_lc_mib_sysctl.namelen = 6;
	m.m_lc_mib_sysctl.namep = (vir_bytes) name;
	memcpy(m.m_lc_mib_sysctl.name, name, sizeof(*name) * 6);
	r = shim_call(MIB_PROC_NR, MIB_SYSCTL, &m, &res);
	if (r == 0 || r == FBSD_ENOMEM)
		*oldlenp = m.m_mib_lc_sysctl.oldlen;
	return r;
}

/* The sysctl of 'name' (6 numbers) for the interface list. */
int
shim_route_iflist(const int *name, void *oldp, size_t *oldlenp)
{
	int mname[6];
	uint8_t *buf, *p, *end;
	size_t len, size, total, n;
	int longform = name[4] == FBSD_NET_RT_IFLISTL, r;

	mname[0] = CTL_NET;
	mname[1] = PF_ROUTE;
	mname[2] = 0;
	mname[3] = name[3] == FBSD_AF_INET6 ? AF_INET6 : name[3];
	mname[4] = NET_RT_IFLIST;
	mname[5] = name[5];

	/* Get the NetBSD list, with space for interfaces that come between
	 * the two calls.
	 */
	len = 0;
	if ((r = mib_call(mname, NULL, &len)) != 0)
		return r;
	size = len + len / 2 + 4096;
	if ((buf = shim_buf_get(size)) == NULL)
		return FBSD_ENOMEM;
	len = size;
	if ((r = mib_call(mname, buf, &len)) != 0)
		goto out;

	total = 0;
	end = buf + len;
	for (p = buf; p + 4 <= end &&
	    ((struct if_msghdr *) p)->ifm_msglen != 0;
	    p += ((struct if_msghdr *) p)->ifm_msglen) {
		n = msg_out(p, longform, NULL);
		if (oldp != NULL && n != 0) {
			if (total + n > *oldlenp) {
				r = FBSD_ENOMEM;
				break;
			}
			(void) msg_out(p, longform, (uint8_t *) oldp + total);
		}
		total += n;
	}
	*oldlenp = oldp == NULL ? total + total / 2 : total;
out:
	shim_buf_put(buf, size);
	return r;
}
