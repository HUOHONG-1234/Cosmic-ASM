#ifndef COSMIC_AUDIO_H
#define COSMIC_AUDIO_H

/* v16: Windows MCI audio (dynamic winmm.dll); non-Windows stubs. */
int audio_bgm(const char *path, int volume);
void audio_bgm_stop(void);
int audio_se(const char *path, int volume);
void audio_stop_all(void);
int audio_set_volume(int volume);
int audio_master_volume(int volume);
const char *audio_last_error(void);
void audio_poll(void);
void audio_close(void);

#endif
