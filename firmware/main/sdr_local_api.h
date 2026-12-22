/* Local (on-device) access to the ESP32-S3 receiver state and capture path.
 * Every function except local_ui_run() is implemented in
 * main/targets/esp32s3/receiver.c and shares the radio lock with the serial
 * burst protocol. The caller must hold the lock (sdr_local_lock) around
 * sdr_local_set_frequency(), sdr_local_set_gain(), sdr_local_get_gain(),
 * sdr_local_capture(), and while reading sdr_local_iq(). */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool manual;       /* true: manual gain; false: hardware AGC */
    unsigned code;     /* manual gain index (meaningful when manual) */
    unsigned maximum;  /* highest manual index */
} sdr_local_gain_t;

enum {
    SDR_LOCAL_OK = 0,
    SDR_LOCAL_ERR_RATE,    /* unsupported rate code */
    SDR_LOCAL_ERR_GAIN,    /* gain was not applied */
    SDR_LOCAL_ERR_TIMEOUT, /* dump engine did not complete */
};

/* Radio lock (FreeRTOS mutex). timeout_ms = 0 returns at once. */
bool sdr_local_lock(unsigned timeout_ms);
void sdr_local_unlock(void);

/* Tune to a whole MHz value. Returns false outside the tuning range. */
bool sdr_local_set_frequency(unsigned mhz);
unsigned sdr_local_get_frequency(void);

/* manual = 1 selects manual gain index code; manual = 0 restores AGC. */
bool sdr_local_set_gain(int manual, unsigned code);
void sdr_local_get_gain(sdr_local_gain_t *gain);

/* Capture n raw I/Q words into the receiver's IQ buffer. rate_code is the
 * ESP-SDR rate code: 0 = 80 MS/s, 1 = 40 MS/s, 6 = 16 MS/s. */
int sdr_local_capture(unsigned n, unsigned rate_code, uint32_t *elapsed_us);
/* Raw capture words: bits 0..9 = signed I, bits 10..19 = signed (-Q). */
const uint32_t *sdr_local_iq(void);

/* Runs the Cyber Deck Plus display/controls UI. Does not return. */
void local_ui_run(void);

/* Diagnostic: writes I2C probe and raw button-register state into out. */
void local_ui_debug(char *out, size_t len);

/* Show the touch calibration screen (tap the orange top-left box). */
void local_ui_calibrate(void);

/* Audio output on the Media I/O speaker (NS4168, I2S). Demo: FM audio of
 * the tuned signal. Call with the radio lock held. */
bool sdr_local_audio_start(void);
void sdr_local_audio_stop(void);
bool sdr_local_audio_active(void);
/* Demodulator sink, implemented in local_ui.c and called on core 1. */
void local_ui_audio_sink(int32_t i, int32_t q);
/* Raw IQ10 words from the audio capture, for the live wideband display. */
void local_ui_audio_raw(const uint32_t *w, unsigned n);
unsigned local_ui_audio_pairs(void);
bool local_ui_audio_toggle(void);
bool local_ui_audio_on(void);
