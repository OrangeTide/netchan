/* microser_golden.c : emit the canonical encoded frames as hex.
 *
 * The companion microser_golden.pas encodes the identical message set and
 * prints identical labels. Diffing the two outputs is the wire-compatibility
 * test: if C and Pascal produce the same bytes for the same values, the two
 * implementations of the microser format agree. Running each on x86-64 and on
 * arm32 under qemu and diffing all four proves the format is independent of
 * both language and CPU. The values here match microser_test.c so the vectors
 * read the same across the suite.
 */

#include "microser.h"
#include "microser_proto.h"

#include <stdio.h>

static void
emit(const char *label, const uint8_t *buf, int n)
{
    int i;

    printf("%s ", label);
    if (n < 0) {
        printf("ERR\n");
        return;
    }
    for (i = 0; i < n; i++)
        printf("%02x", buf[i]);
    printf("\n");
}

int
main(void)
{
    uint8_t buf[256];
    int n;

    struct everything e = {
        .u8v = 0xff, .i8v = -128,
        .u16v = 0xbeef, .i16v = -32768,
        .u32v = 0xdeadbeef, .i32v = -2147483647 - 1,
        .u64v = 0xfeedfacecafebeefULL, .i64v = -9223372036854775807LL - 1,
        .blob = (const uint8_t *)"\x01\x02\x03\x04", .blob_len = 4,
        .name = "microser", .name_len = 8,
    };
    struct event ping = { .at = 100, .kind = KIND_PING, .seq = 42 };
    struct event data = {
        .at = 200, .kind = KIND_DATA, .length = 3,
        .payload = (const uint8_t *)"abc", .payload_len = 3,
    };
    struct event bye = { .at = 300, .kind = KIND_BYE, .reason = 7 };
    struct edge edge = { .top = 0x01020304 };

    n = everything_encode(&e, buf, sizeof(buf));
    emit("everything", buf, n);
    n = event_encode(&ping, buf, sizeof(buf));
    emit("event_ping", buf, n);
    n = event_encode(&data, buf, sizeof(buf));
    emit("event_data", buf, n);
    n = event_encode(&bye, buf, sizeof(buf));
    emit("event_bye", buf, n);
    n = edge_encode(&edge, buf, sizeof(buf));
    emit("edge", buf, n);

    n = proto_encode_edge(buf, sizeof(buf), &edge);
    emit("dispatch_edge", buf, n);
    n = proto_encode_event(buf, sizeof(buf), &ping);
    emit("dispatch_event_ping", buf, n);

    return 0;
}
