#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the actual capture pointer/blank helpers with a coherent DMA model."""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile


def function(source, name):
    start = re.search(r'^static [^;{]+?\b' + name + r'\([^;{]*\)\s*\{',
                      source, re.M)
    if start is None:
        raise ValueError(name)
    depth = 1
    for end in range(start.end(), len(source)):
        depth += (source[end] == '{') - (source[end] == '}')
        if depth == 0:
            return source[start.start():end + 1]
    raise ValueError(name)


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--tree', type=Path, default=Path(__file__).resolve().parents[1])
parser.add_argument('--cc', default='cc')
args = parser.parse_args()
source = (args.tree / 'creative_ae9_pcm.c').read_text()
header = (args.tree / 'creative_ae9.h').read_text()
stubs = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define BIT(n) (1U << (n))
#define DIV_ROUND_UP(n,d) (((n)+(d)-1)/(d))
#define rounddown(n,d) ((n)/(d)*(d))
#define min(a,b) ((a)<(b)?(a):(b))
#define min_t(t,a,b) min((t)(a),(t)(b))
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x,v) ((x)=(v))
#define cmpxchg(p,o,n) __sync_val_compare_and_swap((p),(o),(n))
typedef uint32_t u32;
typedef unsigned long snd_pcm_uframes_t;
struct snd_pcm_runtime {
    u32 buffer_size, period_size, rate, delay, frame;
    unsigned char *dma_area;
};
#define bytes_to_frames(rt,n) ((n)/(rt)->frame)
#define frames_to_bytes(rt,n) ((n)*(rt)->frame)
'''
macros = [line for line in (header + '\n' + source).splitlines()
          if re.match(r'#define AE9_CAP_(?:IOC_SET|IOC_FLOOR|NEXT_FIRST|BLANK_ON|GUARD|BLANK)\b', line)]
state = re.search(r'struct ae9_cap_pos \{.*?\n\};', header, re.S).group()
helpers = [function(source, name) for name in (
    'ae9_cap_pos_reset', 'ae9_cap_pos_ioc', 'ae9_cap_floor',
    'ae9_cap_behind', 'ae9_cap_pos', 'ae9_cap_blank')]
main = r'''
static unsigned failures, cases;
static void test(unsigned rate, unsigned frame, unsigned period, unsigned periods)
{
    static unsigned char audio[128 * 1024];
    unsigned buf = period * periods;
    struct snd_pcm_runtime rt = {buf, period, rate, 0, frame, audio};
    struct ae9_cap_pos state = {0};
    unsigned previous = 0, delivered = 0, errors = 0;
    unsigned target = DIV_ROUND_UP(rate, 200);  /* 5 ms, independent of the driver macro. */

    memset(audio, 0, buf * frame);
    ae9_cap_pos_reset(&state);
    state.blank = AE9_CAP_BLANK_ON;
    for (unsigned f = 1; f <= target + 2 * buf + 8; f++) {
        memset(audio + ((f - 1) % buf) * frame, 0x55, frame);
        if (f % period == 0)
            ae9_cap_pos_ioc(&state, (f % buf) * frame);
        unsigned p = ae9_cap_pos(&state, &rt, (f % buf) * frame);
        ae9_cap_blank(&state, &rt, p);
        while (previous != p) {
            for (unsigned b = 0; b < frame; b++) {
                unsigned expected = delivered < target ? 0 : 0x55;
                if (audio[previous * frame + b] != expected) errors++;
            }
            previous = (previous + 1) % buf;
            delivered++;
        }
        if (delivered >= target + 2 * period) break;
    }
    if (errors || delivered < target + 2 * period || state.blank) {
        if (failures < 10)
            printf("FAIL rate=%u frame=%u period=%u buffer=%u errors=%u\n",
                   rate, frame, period, buf, errors);
        failures++;
    }
    cases++;
}
int main(void)
{
    const unsigned rates[] = {16000, 44100, 48000, 88200, 96000};
    for (unsigned r = 0; r < sizeof(rates)/sizeof(rates[0]); r++)
        for (unsigned frame = 4; frame <= 8; frame *= 2)
            for (unsigned bytes = 256; bytes <= 4096; bytes += 128)
                for (unsigned periods = 2; periods <= 32; periods++)
                    test(rates[r], frame, bytes / frame, periods);
    printf("%u layouts, %u failures\n", cases, failures);
    return failures != 0;
}
'''
with tempfile.TemporaryDirectory(prefix='.capture-test-', dir=args.tree) as tmp:
    c = Path(tmp) / 'capture.c'
    executable = Path(tmp) / 'capture'
    c.write_text('\n'.join([stubs, *macros, state, *helpers, main]))
    subprocess.run([args.cc, '-O2', str(c), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
