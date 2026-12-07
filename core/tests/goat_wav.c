/*
 * goat-wav: Offline WAV processor using the pure C11 GOAT Equalizer DSP core.
 * Supports 16-bit PCM and 32-bit IEEE float stereo/mono WAV files so you can
 * test Music & Gaming presets (e.g. Rainbow Six Siege Footsteps) immediately!
 */
#include "goat_dsp.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}
static void wr_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void print_usage(const char *prog) {
    printf("GOAT Equalizer — Offline WAV DSP Tool (ISO C11)\n");
    printf("Uso:\n  %s --preset <nome> <input.wav> <output.wav>\n", prog);
    printf("  %s --list\n\n", prog);
    printf("Preset disponibili:\n");
    printf("  music-flat       Musica — Flat / Riferimento (Limiter Lookahead)\n");
    printf("  music-warm       Musica — Calda Hi-Fi\n");
    printf("  music-vocal      Musica — Chiarezza Vocale\n");
    printf("  r6-footsteps     Gaming — Rainbow Six Siege (Passi & Tattico, 0 ms)\n");
    printf("  r6-night         Gaming — Rainbow Six Siege (Night Mode Max, 0 ms)\n");
    printf("  fps-competitive  Gaming — FPS Competitivo Generico (0 ms)\n");
}

static int load_preset(const char *name, goat_chain_config_t *cfg) {
    if (strcmp(name, "music-flat") == 0) { goat_preset_music_flat(cfg); return 0; }
    if (strcmp(name, "music-warm") == 0) { goat_preset_music_warm_hifi(cfg); return 0; }
    if (strcmp(name, "music-vocal") == 0) { goat_preset_music_vocal_clarity(cfg); return 0; }
    if (strcmp(name, "r6-footsteps") == 0) { goat_preset_gaming_r6_footsteps(cfg); return 0; }
    if (strcmp(name, "r6-night") == 0) { goat_preset_gaming_r6_night_mode(cfg); return 0; }
    if (strcmp(name, "fps-competitive") == 0) { goat_preset_gaming_fps_competitive(cfg); return 0; }
    return -1;
}

int main(int argc, char **argv) {
    if (argc == 2 && (strcmp(argv[1], "--list") == 0 || strcmp(argv[1], "-h") == 0)) {
        print_usage(argv[0]);
        return 0;
    }
    if (argc != 5 || strcmp(argv[1], "--preset") != 0) {
        print_usage(argv[0]);
        return 1;
    }

    goat_chain_config_t cfg;
    if (load_preset(argv[2], &cfg) != 0) {
        fprintf(stderr, "Preset sconosciuto: %s\n", argv[2]);
        return 1;
    }

    FILE *fin = fopen(argv[3], "rb");
    if (!fin) {
        fprintf(stderr, "Impossibile aprire input: %s\n", argv[3]);
        return 1;
    }

    uint8_t riff[12];
    if (fread(riff, 1, 12, fin) != 12 || memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0) {
        fprintf(stderr, "File non valido: atteso header RIFF/WAVE\n");
        fclose(fin);
        return 1;
    }

    uint16_t audio_fmt = 0, channels = 0, bits = 0;
    uint32_t sample_rate = 0, data_bytes = 0;
    long data_offset = -1;

    while (1) {
        uint8_t chdr[8];
        if (fread(chdr, 1, 8, fin) != 8) break;
        uint32_t csize = rd_u32(chdr + 4);
        if (memcmp(chdr, "fmt ", 4) == 0 && csize >= 16) {
            uint8_t fmt[16];
            if (fread(fmt, 1, 16, fin) != 16) break;
            audio_fmt = rd_u16(fmt + 0);
            channels = rd_u16(fmt + 2);
            sample_rate = rd_u32(fmt + 4);
            bits = rd_u16(fmt + 14);
            if (csize > 16) fseek(fin, (long)(csize - 16), SEEK_CUR);
        } else if (memcmp(chdr, "data", 4) == 0) {
            data_offset = ftell(fin);
            data_bytes = csize;
            break;
        } else {
            fseek(fin, (long)(csize + (csize & 1u)), SEEK_CUR);
        }
    }

    if (data_offset < 0 || (channels != 1 && channels != 2) ||
        !((audio_fmt == 1 && bits == 16) || (audio_fmt == 3 && bits == 32))) {
        fprintf(stderr, "Formato WAV non supportato (supportati: 16-bit PCM o 32-bit float, mono/stereo)\n");
        fclose(fin);
        return 1;
    }

    size_t bytes_per_sample = bits / 8u;
    size_t num_frames = data_bytes / (bytes_per_sample * channels);
    float *stereo = (float *)calloc(num_frames * 2u, sizeof(float));
    if (!stereo) {
        fprintf(stderr, "Memoria insufficiente\n");
        fclose(fin);
        return 1;
    }

    fseek(fin, data_offset, SEEK_SET);
    if (audio_fmt == 1 && bits == 16) {
        for (size_t i = 0; i < num_frames; ++i) {
            uint8_t raw[4];
            if (fread(raw, 1, (size_t)(2u * channels), fin) != (size_t)(2u * channels)) break;
            int16_t l = (int16_t)rd_u16(raw);
            int16_t r = (channels == 2) ? (int16_t)rd_u16(raw + 2) : l;
            stereo[2 * i] = (float)l / 32768.0f;
            stereo[2 * i + 1] = (float)r / 32768.0f;
        }
    } else {
        for (size_t i = 0; i < num_frames; ++i) {
            float raw[2];
            if (fread(raw, sizeof(float), channels, fin) != channels) break;
            stereo[2 * i] = raw[0];
            stereo[2 * i + 1] = (channels == 2) ? raw[1] : raw[0];
        }
    }
    fclose(fin);

    goat_chain_state_t st;
    goat_chain_init(&st, (double)sample_rate);
    goat_chain_set_config(&st, &cfg);
    goat_chain_reset(&st);

    const size_t blk = 512;
    float worst_comp_gr = 0.0f;
    float worst_lim_gr = 0.0f;
    for (size_t pos = 0; pos < num_frames; pos += blk) {
        size_t n = num_frames - pos;
        if (n > blk) n = blk;
        goat_chain_process_interleaved_f32(&st, stereo + 2u * pos, n);
        if (st.telemetry.comp_gr_db < worst_comp_gr) worst_comp_gr = st.telemetry.comp_gr_db;
        if (st.telemetry.limiter_gr_db < worst_lim_gr) worst_lim_gr = st.telemetry.limiter_gr_db;
    }

    FILE *fout = fopen(argv[4], "wb");
    if (!fout) {
        fprintf(stderr, "Impossibile aprire output: %s\n", argv[4]);
        free(stereo);
        return 1;
    }

    uint32_t out_data_bytes = (uint32_t)(num_frames * 4u); /* 16-bit stereo PCM output */
    uint8_t hdr[44];
    memcpy(hdr + 0, "RIFF", 4);
    wr_u32(hdr + 4, 36u + out_data_bytes);
    memcpy(hdr + 8, "WAVEfmt ", 8);
    wr_u32(hdr + 16, 16u);
    wr_u16(hdr + 20, 1u); /* PCM */
    wr_u16(hdr + 22, 2u); /* Stereo */
    wr_u32(hdr + 24, sample_rate);
    wr_u32(hdr + 28, sample_rate * 4u);
    wr_u16(hdr + 32, 4u);
    wr_u16(hdr + 34, 16u);
    memcpy(hdr + 36, "data", 4);
    wr_u32(hdr + 40, out_data_bytes);
    fwrite(hdr, 1, 44, fout);

    for (size_t i = 0; i < num_frames * 2u; ++i) {
        float x = stereo[i];
        if (x > 1.0f) x = 1.0f;
        if (x < -1.0f) x = -1.0f;
        int32_t s = (int32_t)lrintf(x * 32767.0f);
        if (s > 32767) s = 32767;
        if (s < -32768) s = -32768;
        uint8_t b[2];
        wr_u16(b, (uint16_t)(int16_t)s);
        fwrite(b, 1, 2, fout);
    }

    fclose(fout);
    free(stereo);

    printf("GOAT Equalizer: processati %zu frame @ %u Hz (preset: %s)\n", num_frames, sample_rate, argv[2]);
    printf("  Latenza catena: %u campioni | Max Comp GR: %.2f dB | Max Limiter GR: %.2f dB\n",
           goat_chain_latency_samples(&st), worst_comp_gr, worst_lim_gr);
    return 0;
}
