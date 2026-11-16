/* dtsdectest: runs src/core/dca over a DTS stream (raw .dts frames).
     dtsdectest <in.dts> <out.f32>              decodes to interleaved 32-bit float
     dtsdectest <in.dts> -c <ref.f32>           compares with a reference decode:
         ffmpeg -i in.dts -f f32le ref.f32
     dtsdectest <in.dts> -s <out.f32>           writes our stereo downmix instead
     dtsdectest <in.dts> -cs <ref2.f32>         compares the downmix with ffmpeg -ac 2
   The decoder's channel order is FFmpeg's (L R C LFE Ls Rs), so the files compare directly. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../src/core/dca/dts.h"

int main(int argc, char **argv)
{
    FILE *in, *ref = NULL, *out = NULL;
    long size;
    uint8_t *data;
    int stereo = 0;

    if (argc < 3) {
        fprintf(stderr, "usage: dtsdectest <in.dts> <out.f32> | -c <ref.f32> | -s <out.f32> | -cs <ref2.f32>\n");
        return 2;
    }
    in = fopen(argv[1], "rb");
    if (!in)
        return 1;
    fseek(in, 0, SEEK_END);
    size = ftell(in);
    rewind(in);
    data = malloc((size_t)size + 8);
    if (!data || fread(data, 1, (size_t)size, in) != (size_t)size)
        return 1;
    fclose(in);
    if (argc > 3 && !strcmp(argv[2], "-c"))
        ref = fopen(argv[3], "rb");
    else if (argc > 3 && !strcmp(argv[2], "-cs")) {
        stereo = 1;
        ref = fopen(argv[3], "rb");
    } else if (argc > 3 && !strcmp(argv[2], "-s")) {
        stereo = 1;
        out = fopen(argv[3], "wb");
    } else
        out = fopen(argv[2], "wb");
    if (!ref && !out)
        return 1;

    dtsdec *d = dtsdec_open();
    static float buf[DTS_MAX_CHANNELS][DTS_MAX_SAMPLES], lr[2][DTS_MAX_SAMPLES];
    float *ch[DTS_MAX_CHANNELS];
    for (int i = 0; i < DTS_MAX_CHANNELS; i++)
        ch[i] = buf[i];
    double sig[DTS_MAX_CHANNELS] = { 0 }, err[DTS_MAX_CHANNELS] = { 0 }, maxd = 0;
    double sum_ours = 0, sum_ref = 0;
    long frames = 0, bad = 0, samples = 0, played = 0;
    int nch = 0, rate = 48000;
    clock_t t0 = clock();
    for (long pos = 0; pos + 16 <= size;) {
        dts_info info;
        if (dts_parse_info(data + pos, (uint32_t)(size - pos), &info) < 0) {
            pos++;
            continue;
        }
        if (pos + (long)info.frame_size > size)
            break;
        int n = dtsdec_decode(d, data + pos, info.frame_size, ch);
        pos += info.frame_size;
        frames++;
        played += info.samples;
        rate = info.sample_rate;
        if (n < 0) {
            bad++;
            n = info.channels;
        }
        nch = n;
        int outch = n;
        if (stereo) {
            dtsdec_downmix(d, ch, lr[0], lr[1], info.samples);
            ch[0] = lr[0];
            ch[1] = lr[1];
            outch = 2;
        }
        for (int s = 0; s < info.samples; s++)
            for (int c = 0; c < outch; c++) {
                float v = ch[c][s];
                if (out) {
                    fwrite(&v, 4, 1, out);
                } else if (ref) {
                    float r;
                    if (fread(&r, 4, 1, ref) != 1) { ref = NULL; break; }
                    double e = (double)v - r;
                    sig[c] += (double)r * r;
                    err[c] += e * e;
                    sum_ours += (double)v * v;
                    sum_ref += (double)r * r;
                    if (fabs(e) > maxd) maxd = fabs(e);
                    samples++;
                }
            }
        for (int i = 0; i < DTS_MAX_CHANNELS; i++)
            ch[i] = buf[i];
    }
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    printf("%ld frames (%ld damaged), %d channels, in %.2f s, %.0fx real time\n", frames, bad, nch,
           secs, (double)played / rate / (secs > 0 ? secs : 1));
    if (samples) {
        int oc = stereo ? 2 : nch;
        printf("SNR per channel:");
        for (int c = 0; c < oc; c++)
            printf(" %.1f", 10 * log10(sig[c] / (err[c] > 0 ? err[c] : 1e-30)));
        printf(" dB over %ld samples; largest difference %.7f (%.2f LSB at 16 bits)\n",
               samples, maxd, maxd * 32768);
        printf("level ours/ref %.4f (%.2f dB)\n", sqrt(sum_ours / sum_ref),
               10 * log10(sum_ours / sum_ref));
    }
    dtsdec_close(d);
    free(data);
    return 0;
}
