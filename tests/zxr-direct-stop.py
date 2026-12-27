#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the ZxR Direct and DSP routes with scripted queue and XRAM reads."""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--tree", type=Path, default=Path(__file__).resolve().parents[1])
tree = parser.parse_args().tree
seq = (tree / "creative_zxr_seq.c").read_text()
core = (tree / "creative_ae9_core.c").read_text()


def function(src, name):
    match = re.search(r"^static int " + name + r"\([^;{]*\)\s*\{.*?^}", src, re.M | re.S)
    assert match, name
    return match.group()


code = r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
enum zxr_dsp_playback_ref {
    ZXR_DSP_REF_ABSENT, ZXR_DSP_REF_OWNED, ZXR_DSP_REF_UNKNOWN
};
struct creative_chip {
    pthread_mutex_t replay_mutex;
    enum zxr_dsp_playback_ref zxr_dsp_playback_ref;
    int zxr_dsp_ref_bindings, zxr_dsp_ref_floor;
    int zxr_mutex, r51_q_unread, r51_q_failing;
};
static struct creative_chip card = {.replay_mutex = PTHREAD_MUTEX_INITIALIZER,
                                    .zxr_mutex = 1};
static int samples[101], n, xram, reads, stops, sleeps, releases, first_idle;
static int stop_error, poll_error, failures;
static int selected, commands, actual_refs, host, wuh, writes, applied;
#define CONTROL_PARAM_STREAM_ID 24
#define CONTROL_PARAM_STREAM_CONTROL 28
#define CONTROL_PARAM_STREAMS_CHANNELS 27
#define U8_MAX 255
#define BIT(i) (1U << (i))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define AE9_XRAM_STREAM0C_REFS 0x0c
#define AE9_XRAM_SLOT_NEXT 0x1600
#define AE9_RT_APPLY 0x200000
#define ZXR_ROUTE_WORDS 256
#define DECLARE_BITMAP(b,n) bool b[n]
#define bitmap_zero(b,n) memset(b, 0, sizeof(b))
#define test_bit(i,b) ((b)[i])
#define test_and_set_bit(i,b) ((b)[i] ? true : ((b)[i] = true, false))
#define creative_ae9_dead(c) false
struct zxr_route_entry { u8 slot; u32 value; };
#define AE9_XRAM_STREAM_REFS(s) (s)
#define lockdep_assert_held(p) do { \
    if ((void *)(p) == (void *)&card.replay_mutex) check_access(false); \
    else assert((void *)(p) == (void *)&card.zxr_mutex && card.zxr_mutex); \
} while (0)
#define dev_warn_ratelimited(...) ((void)0)
#define dev_info(...) ((void)0)
#define ae9_dbg(...) ((void)0)
#define mutex_lock(p) assert(!pthread_mutex_lock(p))
#define mutex_unlock(p) do { releases++; assert(!pthread_mutex_unlock(p)); } while (0)
#define read_poll_timeout(f,r,cond,delay,budget,first,chip,addr) \
    (check_access(true), assert((delay) == 1000 && (budget) == 100000), \
     assert((addr) == 0x0c || ((addr) == 0x14 && stops == 1)), \
     (r) = (addr) == 0x14 ? 0 : actual_refs, poll_error)

static void *contender(void *arg)
{
    bool must_acquire = *(bool *)arg;
    int result = pthread_mutex_trylock(&card.replay_mutex);
    assert(result == (must_acquire ? 0 : EBUSY));
    if (!result)
        assert(!pthread_mutex_unlock(&card.replay_mutex));
    return NULL;
}

static void check_access(bool available)
{
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, contender, &available));
    assert(!pthread_join(thread, NULL));
}

static int ae9_8051_queue_depth(struct creative_chip *chip)
{
    check_access(false);
    assert(n < 101);
    int d = samples[n++];
    if (d)
        first_idle = -1;
    else if (first_idle < 0)
        first_idle = releases;
    return d;
}

static void usleep_range(int low, int high)
{
    assert(low == 1000 && high == 1500 && samples[n-1] > 0);
    check_access(true);
    sleeps++;
}

static int ae9_8051_xram_byte_locked(struct creative_chip *chip, u16 address)
{
    check_access(false);
    assert(n && samples[n-1] == 0);
    if (first_idle != releases)
        failures++;
    reads++;
    switch (address) {
    case 0x14: return xram;
    case 0x0c:
        first_idle = -1;  /* Next DSP verification starts a new wait. */
        return commands ? actual_refs : xram;
    case 0x1578 + 7: return 1;
    case 0x1578 + 0x14: return 2;
    case AE9_XRAM_SLOT_NEXT + 1:
    case AE9_XRAM_SLOT_NEXT + 2: return 0xff;
    default: assert(false);
    }
}

static int ae9_8051_xram_byte(struct creative_chip *chip, u16 address)
{
    check_access(true);
    assert(address == 5 || address == 11);
    return address == 5 ? host : wuh;
}

static int zxr_param(struct creative_chip *chip, int param, int value)
{
    if (param == CONTROL_PARAM_STREAM_ID)
        selected = value;
    if (selected == 0x14) {
        if (first_idle != releases)
            failures++;
        else
            check_access(false);
        assert(reads == 1 && xram == 1);
    } else {
        check_access(true);
        assert(selected == 0x0c);
    }
    if (param != CONTROL_PARAM_STREAM_CONTROL)
        return 0;
    if (selected == 0x14) {
        assert(!value);
        stops++;
    } else {
        commands++;
    }
    return stop_error;
}

static int ae9_chipio_read_pair(struct creative_chip *chip, u32 addr,
                                u32 *value, unsigned int *unsteady)
{
    check_access(false);
    if (first_idle != releases) failures++;
    *value = BIT(16) | (addr == 0x190004 || writes ? 3 : 4);
    return 0;
}

static int creative_dsp_chipio_write(struct creative_chip *chip, u32 addr, u32 value)
{
    check_access(false);
    if (first_idle != releases) failures++;
    if (addr == AE9_RT_APPLY) {
        assert(writes == 1 && value == 1);
        applied++;
    } else {
        assert(addr == 0x190008 && value == (BIT(16) | 3));
        writes++;
    }
    return 0;
}

#define creative_dsp_chipio_addr_invalidate() check_access(false)
'''
code += function(core, "ae9_8051_wait_idle_q") + "\n"
code += function(seq, "zxr_stream") + "\n"
code += seq[seq.index("#define ZXR_PLAYBACK_STREAM"):
            seq.index("static int zxr_playback_route(")]
code += function(seq, "zxr_direct_copy_routes") + "\n"
code += r'''
static void run(int value, int expected, int probes, int waits, int nr, int ns)
{
    n = reads = stops = sleeps = releases = 0;
    first_idle = -1;
    xram = value;
    int result = zxr_stop_playback_route(&card);
    check_access(true);
    printf("ret=%d probes=%d waits=%d reads=%d stops=%d\n",
           result, n, sleeps, reads, stops);
    if (result != expected || n != probes || waits != sleeps ||
        reads != nr || stops != ns)
        failures++;
}

static void reset(void)
{
    memset(samples, 0, sizeof(samples));
    n = reads = stops = sleeps = releases = commands = writes = applied = 0;
    first_idle = -1;
    host = wuh = stop_error = poll_error = 0;
    card.zxr_dsp_playback_ref = ZXR_DSP_REF_ABSENT;
}

#define EXPECT(expr) do { if (!(expr)) { puts("FAIL " #expr); failures++; } } while (0)

static void routes(void)
{
    reset();
    samples[1] = 1;
    EXPECT(zxr_direct_copy_routes(&card, 1, false) == 0);
    EXPECT(n == 4 && sleeps == 1 && applied == 1);
    check_access(true);
    reset();
    samples[1] = -EIO;
    EXPECT(zxr_direct_copy_routes(&card, 1, false) == -EIO);
    EXPECT(!reads && !writes && !applied && card.r51_q_failing);
    check_access(true);
    reset();
    EXPECT(zxr_direct_copy_routes(&card, 2, false) == -EIO);
    EXPECT(!writes && !applied && !card.r51_q_failing);
    check_access(true);

    reset();
    samples[1] = 1;
    xram = 0;
    actual_refs = 1;
    EXPECT(zxr_set_dsp_playback_ref(&card, true) == 0);
    EXPECT(n == 4 && sleeps == 1 && commands == 1);
    EXPECT(card.zxr_dsp_playback_ref == ZXR_DSP_REF_OWNED);
    check_access(true);

    reset();
    /* A failed command can still take effect. Recheck under a fresh budget. */
    stop_error = -EIO;
    samples[3] = 1;
    EXPECT(zxr_set_dsp_playback_ref(&card, true) == 0);
    EXPECT(n == 6 && sleeps == 1 && commands == 1);
    EXPECT(card.zxr_dsp_playback_ref == ZXR_DSP_REF_OWNED);
    check_access(true);

    reset();
    stop_error = -EIO;
    samples[3] = -EIO;
    EXPECT(zxr_set_dsp_playback_ref(&card, true) == -EIO);
    EXPECT(card.zxr_dsp_playback_ref == ZXR_DSP_REF_UNKNOWN);
    EXPECT(card.r51_q_failing && commands == 1);
    stop_error = 0;
    wuh = 1;
    EXPECT(zxr_set_dsp_playback_ref(&card, true) == -EAGAIN);
    wuh = 0;
    EXPECT(zxr_set_dsp_playback_ref(&card, true) == 0);
    EXPECT(commands == 1 && !card.r51_q_failing);
    check_access(true);

    reset();
    card.zxr_dsp_playback_ref = ZXR_DSP_REF_OWNED;
    host = xram = 1;
    EXPECT(zxr_set_dsp_playback_ref(&card, false) == -EIO);
    EXPECT(!commands);
    check_access(true);

    for (int dsp = 0; dsp < 2; dsp++) {
        reset();
        for (int i = 0; i < 100; i++)
            samples[i] = 1;
        int ret = dsp ? zxr_set_dsp_playback_ref(&card, true) :
                        zxr_direct_copy_routes(&card, 1, false);
        EXPECT(ret == -ETIMEDOUT && n == 100 && sleeps == 99);
        EXPECT(!reads && !commands && !writes && !applied);
        check_access(true);
    }
}

int main(void)
{
    samples[1] = 1;
    run(1, 0, 4, 1, 1, 1);
    samples[1] = -EIO;
    run(1, -EIO, 2, 0, 0, 0);
    EXPECT(card.r51_q_unread == 1 && card.r51_q_failing);
    samples[1] = 0;
    samples[0] = -EIO;
    run(1, -EIO, 1, 0, 0, 0);
    EXPECT(card.r51_q_unread == 2 && card.r51_q_failing);
    samples[0] = 0;
    run(-EIO, -EIO, 2, 0, 1, 0);
    EXPECT(card.r51_q_unread == 2 && !card.r51_q_failing);
    run(0, 0, 2, 0, 1, 0);
    run(2, -EBUSY, 2, 0, 1, 0);
    stop_error = -EIO;
    run(1, -EIO, 2, 0, 1, 1);
    stop_error = 0;
    poll_error = -ETIMEDOUT;
    run(1, -ETIMEDOUT, 2, 0, 1, 1);
    poll_error = 0;
    for (int i = 0; i < 98; i++)
        samples[i] = 1;
    run(1, 0, 100, 98, 1, 1);
    samples[98] = 1;
    run(1, -ETIMEDOUT, 100, 99, 0, 0);
    samples[99] = 1;
    run(1, -ETIMEDOUT, 100, 99, 0, 0);
    routes();
    EXPECT(card.r51_q_unread == 4 && !card.r51_q_failing);
    printf("failures=%d\n", failures);
    return failures != 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "stop.c"
    binary = Path(tmp) / "stop"
    source.write_text(code)
    subprocess.run(["cc", "-pthread", "-Wall", "-Wno-unused-function",
                    str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=10)
