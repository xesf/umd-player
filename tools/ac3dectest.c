/* ac3dectest: runs src/core/ac3dec.c over an AC-3 stream (raw .ac3 frames).
     ac3dectest <in.ac3> <out.f32>              decodes to interleaved 32-bit float
     ac3dectest <in.ac3> -c <ref.f32>           compares with a reference decode:
         ffmpeg -drc_scale 0 -i in.ac3 -f f32le ref.f32
     ac3dectest <in.ac3> -s <out.f32>           writes our stereo downmix instead
   Output channels follow FFmpeg's order (L R C LFE Ls Rs) so the files compare directly. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../src/core/ac3dec.h"

int main(int argc, char **argv)
{
    FILE *in, *ref = NULL, *out = NULL;
    long size;
    uint8_t *data;
    int stereo = 0;

    if (argc < 3) {
        fprintf(stderr, "usage: ac3dectest <in.ac3> <out.f32> | -c <ref.f32> | -s <out.f32>\n");
        return 2;
    }
    in = fopen(argv[1], "rb");
    if (!in)
        return 1;
    fseek(in, 0, SEEK_END);
    size = ftell(in);
    rewind(in);
    data = malloc((size_t)size + 8);
    if (fread(data, 1, (size_t)size, in) != (size_t)size)
        return 1;
    fclose(in);
    if (!strcmp(argv[2], "-c"))
        ref = fopen(argv[3], "rb");
    else if (!strcmp(argv[2], "-s")) {
        stereo = 1;
        out = fopen(argv[3], "wb");
    } else
        out = fopen(argv[2], "wb");
    if (!ref && !out)
        return 1;

    ac3dec *d = ac3dec_open();
    static float buf[AC3_MAX_CHANNELS][AC3_FRAME_SAMPLES], lr[2][AC3_FRAME_SAMPLES];
    float *ch[AC3_MAX_CHANNELS];
    for (int i = 0; i < AC3_MAX_CHANNELS; i++)
        ch[i] = buf[i];
    double sig = 0, err = 0, maxd = 0;
    long frames = 0, bad = 0, samples = 0;
    clock_t t0 = clock();
    for (long pos = 0; pos + 7 <= size;) {
        ac3_info info;
        if (ac3_parse_info(data + pos, (uint32_t)(size - pos), &info) < 0) {
            pos++;
            continue;
        }
        if (pos + (long)info.frame_size > size)
            break;
        int n = ac3dec_decode(d, data + pos, info.frame_size, ch);
        pos += info.frame_size;
        frames++;
        if (n < 0) {
            bad++;
            n = info.channels;
        }
        /* bitstream order to FFmpeg's order */
        int map[6], nf = info.channels - info.lfe, k = 0;
        if (info.acmod == 3 || info.acmod == 5 || info.acmod == 7) {
            map[k++] = 0; map[k++] = 2; map[k++] = 1;
            if (info.lfe) map[k++] = nf;
            for (int i = 3; i < nf; i++) map[k++] = i;
        } else {
            map[k++] = 0;
            if (nf > 1) map[k++] = 1;
            if (info.lfe) map[k++] = nf;
            for (int i = 2; i < nf; i++) map[k++] = i;
        }
        if (stereo) {
            ac3dec_downmix(d, ch, lr[0], lr[1]);
            for (int s = 0; s < AC3_FRAME_SAMPLES; s++)
                fwrite(&lr[0][s], 4, 1, out), fwrite(&lr[1][s], 4, 1, out);
            continue;
        }
        for (int s = 0; s < AC3_FRAME_SAMPLES; s++)
            for (int c = 0; c < n; c++) {
                float v = ch[map[c]][s];
                if (out) {
                    fwrite(&v, 4, 1, out);
                } else {
                    float r;
                    if (fread(&r, 4, 1, ref) != 1) { ref = NULL; goto done; }
                    double e = (double)v - r;
                    sig += (double)r * r;
                    err += e * e;
                    if (fabs(e) > maxd) maxd = fabs(e);
                    samples++;
                }
            }
    }
done:;
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    printf("%ld frames (%ld damaged) in %.2f s, %.0fx real time\n", frames, bad, secs,
           frames * (AC3_FRAME_SAMPLES / 48000.0) / (secs > 0 ? secs : 1));
    if (samples)
        printf("SNR %.1f dB over %ld samples; largest difference %.6f (%.1f LSB at 16 bits)\n",
               10 * log10(sig / (err > 0 ? err : 1e-30)), samples, maxd, maxd * 32768);
    ac3dec_close(d);
    return 0;
}
