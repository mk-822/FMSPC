#ifndef FMSPC_PLAYER_MDX_MEM_H
#define FMSPC_PLAYER_MDX_MEM_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

typedef struct {
    int note;           // 0..95 for FM, sample index for PCM, -1 when key-off/rest
    int last_note;      // last valid note (for display)
    int volume;         // 0..127
    int voice;          // program/voice number 0..255
    int pan;            // 0=N, 1=L, 2=R, 3=C
    int detune;         // detune value
    int gate;           // gate remaining (>0 means key is held)
    int counter;        // step counter
    int mml_ptr;        // current MML offset
    int loop_count;     // infinite_loop_times
    int key_on;         // 1 if active note
} MdxTrackState;

typedef struct {
    int tempo;          // Timer-B value (0..255)
    long total_count;   // total clocks
    long elapsed_ms;    // elapsed time in ms
    int tracks;         // 9 or 16
    int is_pcm8;        // 1 if PCM8 mode
    int has_pdx;        // 1 if PDX loaded
    int loop_count;     // minimum loop count across tracks
    MdxTrackState track[16];
} MdxPlayerState;

typedef struct MdxMemHandle MdxMemHandle;

MdxMemHandle* mdx_mem_open(const unsigned char* mdx_buf, int mdx_len,
                           const unsigned char* pdx_buf, int pdx_len,
                           int sample_rate, int max_loops);
void mdx_mem_close(MdxMemHandle* h);
int  mdx_mem_calc_sample(MdxMemHandle* h, short* buf, int frames);
int  mdx_mem_skip_ms(MdxMemHandle* h, long target_ms);
void mdx_mem_get_state(MdxMemHandle* h, MdxPlayerState* out_state);
void mdx_mem_get_title(MdxMemHandle* h, char* out_buf, int buf_size);
int  mdx_mem_get_length_sec(MdxMemHandle* h);
void mdx_mem_set_volumes(MdxMemHandle* h, int fm_vol, int pcm_vol, int master_vol);

#ifdef __cplusplus
}
#endif

#endif // FMSPC_PLAYER_MDX_MEM_H
