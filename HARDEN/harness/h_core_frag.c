/* h_core_frag.c : reproduce the fragment-reassembly compaction overflow (core
 * H-001). Includes the real core with a one-buffer pool so the pool store is
 * the last region of the allocation; an overflow past it lands in an ASan
 * redzone, which makes the falsifier discriminate (silent after the fix). */
#include "netchan.c"
#include <stdio.h>

static void
put_frame(uint8_t *p, uint8_t chan, uint16_t seq, uint16_t dl, uint8_t idx,
          uint8_t total)
{
    p[0] = NC_FRAME_DATA; p[1] = chan;
    wr16(p + 2, seq); wr16(p + 4, dl);
    p[6] = idx; p[7] = total;
}

int
main(void)
{
    struct netchan_sizing s;
    struct netchan_conn *c;
    struct netchan_chan *ch;
    static uint8_t f0[8 + 2048];
    static uint8_t f1[8 + 863];

    s.pool_bufs = 1;      /* pool_store is the last region, size max_msg */
    s.max_msg = 2048;
    s.max_chan = 2;
    c = netchan_open_sized(1, &s);
    if (!c) { printf("open failed\n"); return 2; }

    ch = chan_new(c, 5, NETCHAN_UNRELIABLE, NETCHAN_DIR_RECV, 1, "x");
    if (!ch) { printf("chan failed\n"); return 2; }

    /* fp = mtu(1200) - 15 = 1185. frag0 at off 0 with data_len 2048 passes the
     * off+data_len <= max_msg guard, but it is larger than one fragment. */
    put_frame(f0, 5, 0, 2048, 0, 2); memset(f0 + 8, 0xAA, 2048);
    process_data(c, f0, 8 + 2048);

    /* frag1 at off 1185 with data_len 863 also passes the guard; compaction
     * then memmoves it to pos 2048, which is past the 2048-byte buffer. */
    put_frame(f1, 5, 0, 863, 1, 2); memset(f1 + 8, 0xBB, 863);
    process_data(c, f1, 8 + 863);

    printf("survived\n");
    netchan_close(c);
    return 0;
}
