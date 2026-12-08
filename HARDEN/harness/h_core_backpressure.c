/* h_core_backpressure.c : reproduce the reliable-delivery over-ack (core H-002).
 *
 * Feed 64 in-order one-byte reliable messages to a receiver without reading any.
 * The receive ring holds 63, so the 64th cannot be stored. After the fix the
 * receiver does not advance past or acknowledge the message it dropped:
 * recv_seq is 63 and the ACK reports 62. Before the fix recv_seq reached 64 and
 * the ACK reported 63, acknowledging a message that was never delivered. */
#include "netchan.c"
#include <stdio.h>

int
main(void)
{
    struct netchan_conn *c = netchan_open(1);
    struct netchan_chan *ch;
    uint8_t f[9];
    int i;

    if (!c) { printf("open failed\n"); return 2; }
    ch = chan_new(c, 3, NETCHAN_RELIABLE, NETCHAN_DIR_RECV, 1, "x");
    if (!ch) { printf("chan failed\n"); return 2; }

    for (i = 0; i < 64; i++) {
        f[0] = NC_FRAME_DATA; f[1] = 3;
        wr16(f + 2, (uint16_t)i);   /* seq */
        wr16(f + 4, 1);             /* data_len */
        f[6] = 0; f[7] = 1;         /* frag idx/total */
        f[8] = (uint8_t)i;          /* payload */
        process_data(c, f, 9);
    }

    printf("recv_seq=%u ack_seq=%u\n", ch->recv_seq, ch->ack_seq);
    if (ch->recv_seq == 63 && ch->ack_seq == 62) {
        printf("survived\n");
        netchan_close(c);
        return 0;
    }
    printf("OVER-ACK: acknowledged a dropped message\n");
    netchan_close(c);
    return 1;
}
