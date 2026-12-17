#include "mdx_mem.h"
#include "mdxmini.h"
#include "class.h"
#include "version.h"

#include <stdlib.h>
#include <string.h>

extern void ym2151_set_logging(int flag, songdata *data);

struct MdxMemHandle {
    t_mdxmini mini;
    int last_note[16];
};

static int parse_mdx_from_memory(MDX_DATA *mdx, const unsigned char *src, int len) {
    if (!mdx || !src || len < 16) return FLAG_FALSE;

    unsigned char *buf = (unsigned char *)malloc((size_t)len + 32);
    if (!buf) return FLAG_FALSE;
    memcpy(buf, src, (size_t)len);
    memset(buf + len, 0, 32);

    mdx->length = len;
    mdx->data = buf;

    // Title parsing (ends with 0x0d 0x0a 0x1a)
    int ptr = 0;
    int i = 0;
    memset(mdx->data_title, 0, sizeof(mdx->data_title));
    while (ptr + 2 < len) {
        if (buf[ptr] == 0x0d && buf[ptr + 1] == 0x0a && buf[ptr + 2] == 0x1a) {
            break;
        }
        if (i < MDX_MAX_TITLE_LENGTH - 1) {
            mdx->data_title[i++] = (char)buf[ptr];
        }
        ptr++;
    }
    if (ptr + 2 >= len) return FLAG_FALSE;
    mdx->data_title[i] = '\0';

    // PDX filename (ends with 0x00)
    ptr += 3;
    memset(mdx->pdx_name, 0, sizeof(mdx->pdx_name));
    i = 0;
    int has_ext = 0;
    mdx->haspdx = FLAG_FALSE;
    while (ptr < len) {
        if (buf[ptr] == 0x00) break;
        mdx->haspdx = FLAG_TRUE;
        if (i < MDX_MAX_PDX_FILENAME_LENGTH - 5) {
            mdx->pdx_name[i++] = (char)buf[ptr];
        }
        ptr++;
    }
    if (ptr >= len) return FLAG_FALSE;
    if (mdx->haspdx == FLAG_TRUE && i >= 4) {
        const char *tail = mdx->pdx_name + i - 4;
        if ((tail[0] == '.') &&
            (tail[1] == 'p' || tail[1] == 'P') &&
            (tail[2] == 'd' || tail[2] == 'D') &&
            (tail[3] == 'x' || tail[3] == 'X')) {
            has_ext = 1;
        }
    }
    if (mdx->haspdx == FLAG_TRUE && !has_ext) {
        strcat(mdx->pdx_name, ".pdx");
    }

    // Standard MDX uses 16-bit offsets. Direct SPC playback and its
    // private Android cache use a marked, big-endian 32-bit table.
    ptr++;
    int wide = len - ptr >= 6 && memcmp(buf + ptr, "\0\0FM32", 6) == 0;
    if (wide) ptr += 6;
    int width = wide ? 4 : 2;
    mdx->base_pointer = ptr;
    mdx->tracks = 9;
    for (i = 0; i <= mdx->tracks; ++i) {
        if (len - ptr < width) return FLAG_FALSE;
        uint32_t offset = 0;
        for (int j = 0; j < width; ++j) offset = (offset << 8) | buf[ptr++];
        if (offset > (uint32_t)(len - mdx->base_pointer)) return FLAG_FALSE;
        int position = mdx->base_pointer + (int)offset;
        if (i == 0) {
            mdx->voice_data_offset = position;
            continue;
        }
        if (position >= len) return FLAG_FALSE;
        if (i == 1) {
            mdx->ispcm8mode = buf[position] == MDX_SET_PCM8_MODE;
            mdx->tracks = mdx->ispcm8mode ? 16 : 9;
        }
        if (wide && (offset < (uint32_t)(4*(mdx->tracks+1)) ||
                     position >= mdx->voice_data_offset ||
                     (i > 1 && position <= mdx->mml_data_offset[i-2]))) return FLAG_FALSE;
        mdx->mml_data_offset[i-1] = position;
    }

    mdx->is_use_pcm8 = FLAG_TRUE;
    mdx->is_use_fm = FLAG_TRUE;
    mdx->is_use_opl3 = FLAG_FALSE;
    strncpy((char *)mdx->version_1, VERSION_TEXT1, MDX_VERSION_TEXT_SIZE - 1);
    strncpy((char *)mdx->version_2, VERSION_TEXT2, MDX_VERSION_TEXT_SIZE - 1);

    return FLAG_TRUE;
}

static int construct_songdata(songdata *sd) {
    memset(sd, 0, sizeof(songdata));
    sd->mdx2151 = _mdx2151_initialize();
    if (!sd->mdx2151) goto fail;
    sd->mdxmml_ym2151 = _mdxmml_ym2151_initialize();
    if (!sd->mdxmml_ym2151) goto fail;
    sd->pcm8 = _pcm8_initialize();
    if (!sd->pcm8) goto fail;
    return 1;
fail:
    if (sd->pcm8) { _pcm8_finalize(sd->pcm8); sd->pcm8 = NULL; }
    if (sd->mdxmml_ym2151) { _mdxmml_ym2151_finalize(sd->mdxmml_ym2151); sd->mdxmml_ym2151 = NULL; }
    if (sd->mdx2151) { _mdx2151_finalize(sd->mdx2151); sd->mdx2151 = NULL; }
    return 0;
}

MdxMemHandle* mdx_mem_open(const unsigned char* mdx_buf, int mdx_len,
                           const unsigned char* pdx_buf, int pdx_len,
                           int sample_rate, int max_loops) {
    MdxMemHandle *h = (MdxMemHandle *)calloc(1, sizeof(MdxMemHandle));
    if (!h) return NULL;
    for (int i = 0; i < 16; i++) h->last_note[i] = -1;

    mdx_set_rate(sample_rate);
    t_mdxmini *data = &h->mini;
    data->nlg_tempo = -1;
    data->songdata = (songdata *)calloc(1, sizeof(songdata));
    if (!data->songdata) {
        free(h);
        return NULL;
    }
    if (!construct_songdata(data->songdata)) {
        free(data->songdata);
        free(h);
        return NULL;
    }

    MDX_DATA *mdx = (MDX_DATA *)calloc(1, sizeof(MDX_DATA));
    if (!mdx) {
        mdx_mem_close(h);
        return NULL;
    }
    data->mdx = mdx;

    if (!parse_mdx_from_memory(mdx, mdx_buf, mdx_len)) {
        mdx_mem_close(h);
        return NULL;
    }

    mdx->is_use_pcm8 = FLAG_TRUE;
    mdx->is_use_fm = FLAG_TRUE;
    mdx->is_use_opl3 = FLAG_FALSE;
    mdx->is_use_ym2151 = FLAG_TRUE;
    mdx->is_use_fm_voice = FLAG_TRUE;
    mdx->fm_wave_form = 0;
    mdx->master_volume = 127;
    mdx->fm_volume = 127;
    mdx->pcm_volume = 127;
    mdx->max_infinite_loops = max_loops > 0 ? max_loops : 1;
    mdx->fade_out_speed = 5;
    mdx->is_output_to_stdout = FLAG_FALSE;
    mdx->is_use_fragment = FLAG_TRUE;
    mdx->dsp_device = NULL;
    mdx->dump_voice = FLAG_FALSE;
    mdx->is_output_titles = FLAG_FALSE;
    mdx->dsp_speed = sample_rate;
    mdx->is_use_reverb = FLAG_FALSE;
    mdx->is_output_to_stdout_in_wav = FLAG_TRUE;

    ym2151_set_logging(1, data->songdata);

    if (mdx_get_voice_parameter(mdx) != 0) {
        mdx_mem_close(h);
        return NULL;
    }

    if (pdx_buf && pdx_len > 0 && mdx->haspdx == FLAG_TRUE) {
        // mdx_open_pdx takes non-const pointer, copy or cast safely (it only reads)
        data->pdx = mdx_open_pdx((unsigned char *)pdx_buf, (long)pdx_len);
        mdx->pdx_enable = FLAG_TRUE;
        if (!data->pdx) {
            mdx->haspdx = FLAG_FALSE;
        }
    } else {
        data->pdx = NULL;
        mdx->haspdx = FLAG_FALSE;
        mdx->pdx_enable = FLAG_TRUE;
    }

    data->self = mdx_parse_mml_ym2151_async_initialize(mdx, data->pdx, data->songdata);
    if (!data->self) {
        mdx_mem_close(h);
        return NULL;
    }

    data->samples = 0;
    data->channels = pcm8_get_output_channels(data->songdata);
    return h;
}

void mdx_mem_close(MdxMemHandle* h) {
    if (!h) return;
    t_mdxmini *data = &h->mini;
    if (data->self) {
        mdx_parse_mml_ym2151_async_finalize(data->songdata);
        data->self = NULL;
    }
    if (data->pdx) {
        mdx_close_pdx(data->pdx);
        data->pdx = NULL;
    }
    if (data->mdx) {
        mdx_close_mdx(data->mdx);
        data->mdx = NULL;
    }
    if (data->songdata) {
        if (data->songdata->pcm8) _pcm8_finalize(data->songdata->pcm8);
        if (data->songdata->mdxmml_ym2151) _mdxmml_ym2151_finalize(data->songdata->mdxmml_ym2151);
        if (data->songdata->mdx2151) _mdx2151_finalize(data->songdata->mdx2151);
        free(data->songdata);
        data->songdata = NULL;
    }
    free(h);
}

int mdx_mem_calc_sample(MdxMemHandle* h, short* buf, int frames) {
    if (!h || !buf || frames <= 0) return 0;
    return mdx_calc_sample(&h->mini, buf, frames);
}

int mdx_mem_skip_ms(MdxMemHandle* h, long target_ms) {
    if (!h || !h->mini.mdx || target_ms <= 0) return 1;
    int more = 1;
    while (more && (h->mini.mdx->elapsed_time / 1000L) < target_ms) {
        more = mdx_calc_log(&h->mini, NULL, 512);
    }
    return more;
}

void mdx_mem_get_state(MdxMemHandle* h, MdxPlayerState* out_state) {
    if (!h || !out_state || !h->mini.mdx) return;
    MDX_DATA *mdx = h->mini.mdx;
    memset(out_state, 0, sizeof(*out_state));
    out_state->tempo = mdx->tempo;
    out_state->total_count = mdx->total_count;
    out_state->elapsed_ms = mdx->elapsed_time / 1000;
    out_state->tracks = mdx->tracks;
    out_state->is_pcm8 = mdx->ispcm8mode;
    out_state->has_pdx = (h->mini.pdx != NULL) ? 1 : 0;

    int min_loop = 999999;
    int ntracks = mdx->tracks;
    if (ntracks > 16) ntracks = 16;
    for (int i = 0; i < 16; i++) {
        MdxTrackState *dst = &out_state->track[i];
        if (i < ntracks) {
            TRACK_WORK *tw = &mdx->track[i];
            dst->note = tw->note;
            if (tw->note >= 0) h->last_note[i] = tw->note;
            dst->last_note = h->last_note[i];
            dst->volume = tw->volume;
            dst->voice = tw->voice;
            dst->pan = tw->phase;
            dst->detune = tw->detune;
            dst->gate = (int)tw->gate;
            dst->counter = (int)tw->counter;
            dst->mml_ptr = tw->current_mml_ptr;
            dst->loop_count = tw->infinite_loop_times;
            dst->key_on = (tw->note >= 0) ? 1 : 0;
            if (i < 8 && tw->infinite_loop_times < min_loop) {
                min_loop = tw->infinite_loop_times;
            }
        } else {
            dst->note = -1;
            dst->last_note = -1;
        }
    }
    out_state->loop_count = (min_loop == 999999) ? 0 : min_loop;
}

void mdx_mem_get_title(MdxMemHandle* h, char* out_buf, int buf_size) {
    if (!out_buf || buf_size <= 0) return;
    out_buf[0] = '\0';
    if (!h || !h->mini.mdx) return;
    strncpy(out_buf, h->mini.mdx->data_title, (size_t)buf_size - 1);
    out_buf[buf_size - 1] = '\0';
}

int mdx_mem_get_length_sec(MdxMemHandle* h) {
    if (!h) return 0;
    return mdx_get_length(&h->mini);
}

void mdx_mem_set_volumes(MdxMemHandle* h, int fm_vol, int pcm_vol, int master_vol) {
    if (!h || !h->mini.mdx) return;
    h->mini.mdx->master_volume = master_vol;
    h->mini.mdx->fm_volume = fm_vol * master_vol / 127;
    h->mini.mdx->pcm_volume = pcm_vol * master_vol / 127;
}
