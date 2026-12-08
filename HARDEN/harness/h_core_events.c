/* h_core_events.c : reproduce the event-ring overflow dropping a lifecycle
 * event (core H-010).
 *
 * One datagram carries 20 zero-length in-order reliable DATA frames followed by
 * a DISCONNECT. Before the fix the 20 data events filled the 15-entry ring and
 * the DISCONNECTED event was dropped, so a caller polling every event never saw
 * the close and could not reap the connection. After the fix the data events
 * coalesce to one and the disconnect is delivered from the poll sideband, so
 * DISCONNECTED always appears. */
#include "netchan.c"
#include <stdio.h>

int
main(void)
{
    struct netchan_conn *c = netchan_open(0);
    struct netchan_chan *ch;
    uint8_t pkt[20 * 8 + 3];
    size_t pos = 0;
    int i, saw_disconnect = 0, saw_data = 0;
    struct netchan_event ev;

    if (!c) { printf("open failed\n"); return 2; }
    c->state = NETCHAN_STATE_CONNECTED;
    ch = chan_new(c, 3, NETCHAN_RELIABLE, NETCHAN_DIR_RECV, 1, "x");
    if (!ch) { printf("chan failed\n"); netchan_close(c); return 2; }

    for (i = 0; i < 20; i++) {
        pkt[pos++] = NC_FRAME_DATA;
        pkt[pos++] = 3;
        wr16(pkt + pos, (uint16_t)i); pos += 2;   /* seq */
        wr16(pkt + pos, 0); pos += 2;              /* data_len 0 */
        pkt[pos++] = 0;                            /* frag idx */
        pkt[pos++] = 1;                            /* frag total */
    }
    pkt[pos++] = NC_FRAME_DISCONNECT;
    pkt[pos++] = 0;
    pkt[pos++] = 0;

    parse_frames(c, pkt, pos);

    while (netchan_poll(c, &ev)) {
        if (ev.type == NETCHAN_EV_DATA) saw_data++;
        if (ev.type == NETCHAN_EV_DISCONNECTED) saw_disconnect = 1;
    }

    printf("data events=%d disconnect=%d\n", saw_data, saw_disconnect);
    if (saw_disconnect) {
        printf("survived\n");
        netchan_close(c);
        return 0;
    }
    printf("LOST DISCONNECTED: the ring dropped the close event\n");
    netchan_close(c);
    return 1;
}
