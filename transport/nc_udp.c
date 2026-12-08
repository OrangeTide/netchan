/* nc_udp.c : UDP transport helpers for netchan */

#include "nc_udp.h"
#ifndef _WIN32
#  include <netinet/in.h>       /* winsock2.h already supplies these */
#endif
#include <string.h>

int
nc_udp_from_sockaddr(struct nc_addr *a, const struct sockaddr *sa,
                     socklen_t salen)
{
    memset(a, 0, sizeof(*a));
    if (!sa)
        return NC_UDP_ERR;

    if (sa->sa_family == AF_INET &&
        salen >= (socklen_t)sizeof(struct sockaddr_in)) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)sa;
        a->len = 7;
        a->a[0] = 4;
        memcpy(a->a + 1, &sin->sin_addr, 4);
        memcpy(a->a + 5, &sin->sin_port, 2);   /* already network order */
        return NC_UDP_OK;
    }

    if (sa->sa_family == AF_INET6 &&
        salen >= (socklen_t)sizeof(struct sockaddr_in6)) {
        const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)sa;
        const uint8_t *ip6 = (const uint8_t *)&sin6->sin6_addr;
        static const uint8_t v4mapped[12] =
            { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };

        /* An IPv4-mapped address (::ffff:a.b.c.d) is the same host as the plain
         * IPv4 a.b.c.d reaching a dual-stack socket. Canonicalize it to family
         * 4 so one peer does not key as two nc_addr values (H-026). */
        if (memcmp(ip6, v4mapped, 12) == 0) {
            a->len = 7;
            a->a[0] = 4;
            memcpy(a->a + 1, ip6 + 12, 4);
            memcpy(a->a + 5, &sin6->sin6_port, 2);
            return NC_UDP_OK;
        }

        /* sin6_scope_id is not carried, so a link-local address cannot
         * round-trip; a caller must not key identity on a link-local peer. */
        a->len = 19;
        a->a[0] = 6;
        memcpy(a->a + 1, &sin6->sin6_addr, 16);
        memcpy(a->a + 17, &sin6->sin6_port, 2);
        return NC_UDP_OK;
    }

    return NC_UDP_ERR;
}

socklen_t
nc_udp_to_sockaddr(const struct nc_addr *a, struct sockaddr_storage *ss)
{
    memset(ss, 0, sizeof(*ss));
    if (!a || a->len == 0)
        return 0;

    if (a->len == 7 && a->a[0] == 4) {
        struct sockaddr_in *sin = (struct sockaddr_in *)ss;
        sin->sin_family = AF_INET;
        memcpy(&sin->sin_addr, a->a + 1, 4);
        memcpy(&sin->sin_port, a->a + 5, 2);
        return sizeof(*sin);
    }

    if (a->len == 19 && a->a[0] == 6) {
        struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)ss;
        sin6->sin6_family = AF_INET6;
        memcpy(&sin6->sin6_addr, a->a + 1, 16);
        memcpy(&sin6->sin6_port, a->a + 17, 2);
        return sizeof(*sin6);
    }

    return 0;
}
