/* h_udp_mapped.c : IPv4-mapped IPv6 canonicalization (transport H-026).
 *
 *   cc -g -fsanitize=address,undefined -I transport \
 *      HARDEN/harness/h_udp_mapped.c transport/nc_udp.c -o h_udp_mapped
 *
 * The same host reaching a dual-stack server appears as a plain IPv4 sockaddr
 * on one path and an IPv4-mapped IPv6 sockaddr (::ffff:a.b.c.d) on another.
 * Packing both must yield the same nc_addr, or anything that keys identity or
 * admission on the bytes sees one peer as two. Before the fix the mapped form
 * packed as family 6 and differed. */
#include "nc_udp.h"
#include <netinet/in.h>
#include <arpa/inet.h>
#include <string.h>
#include <stdio.h>

int
main(void)
{
    struct sockaddr_in v4;
    struct sockaddr_in6 v6;
    struct nc_addr a4, a6;
    uint8_t ip[4] = { 1, 2, 3, 4 };

    memset(&v4, 0, sizeof(v4));
    v4.sin_family = AF_INET;
    v4.sin_port = htons(5000);
    memcpy(&v4.sin_addr, ip, 4);

    memset(&v6, 0, sizeof(v6));
    v6.sin6_family = AF_INET6;
    v6.sin6_port = htons(5000);
    ((uint8_t *)&v6.sin6_addr)[10] = 0xff;   /* ::ffff:1.2.3.4 */
    ((uint8_t *)&v6.sin6_addr)[11] = 0xff;
    memcpy((uint8_t *)&v6.sin6_addr + 12, ip, 4);

    nc_udp_from_sockaddr(&a4, (struct sockaddr *)&v4, sizeof(v4));
    nc_udp_from_sockaddr(&a6, (struct sockaddr *)&v6, sizeof(v6));

    if (a4.len == a6.len && memcmp(a4.a, a6.a, a4.len) == 0) {
        printf("survived\n");
        return 0;
    }
    printf("MISMATCH: mapped IPv6 packed differently from IPv4 (len %u vs %u)\n",
           (unsigned)a4.len, (unsigned)a6.len);
    return 1;
}
