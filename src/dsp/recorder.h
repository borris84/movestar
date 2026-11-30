/* Recording: a live recording, a rolling buffer that can be saved afterwards,
 * and a replay of the last transmission received.
 *
 * The audio callback hands over one block of both directions at a time and takes
 * back replay audio. Everything else, including every file operation, happens on
 * the recorder's own thread. Functions marked "audio" never block. */
#ifndef MV_RECORDER_H
#define MV_RECORDER_H

#include <stddef.h>
#include <stdint.h>

#define MV_REC_RATE 44100
#define MV_REC_BLOCK 128
#define MV_REC_REPLAY_MAX_SECONDS 120 /* of one transmission: its end is kept */
#define MV_REC_REPLAY_LEAD (MV_REC_RATE) /* silence first, for the announcement */

/* mv_rec_block_t.flags */
#define MV_REC_CONNECTED 1
#define MV_REC_RX 2 /* the far end is talking */
#define MV_REC_TX 4 /* we are transmitting */

typedef struct {
    int16_t rx[MV_REC_BLOCK], tx[MV_REC_BLOCK]; /* at 44.1 kHz; silence is zero */
    uint16_t n;
    uint8_t flags;
    uint32_t node; /* connected to, or 0 */
    uint32_t rate; /* the connection's codec rate, or 0 */
} mv_rec_block_t;

typedef enum {
    MV_REC_CONTINUOUS = 0, /* real time */
    MV_REC_COMPRESSED,     /* transmissions only, with a short pause between */
    MV_REC_PER_OVER,       /* one file for each transmission */
    MV_REC_MODES
} mv_rec_mode_t;

typedef struct {
    int mode;
    int pause_ms;    /* compressed: longest silence between transmissions */
    int outgoing;    /* include what we transmit */
    int capture_min; /* length of the rolling buffer; 0 = off */
    int file_min;    /* longest file */
    int time_log;    /* a text file listing when each side talked */
    int full_rate;   /* files at 44.1 kHz, not at the codec's rate */
} mv_rec_cfg_t;

/* What last happened, for announcements. */
typedef enum {
    MV_REC_EV_NONE = 0,
    MV_REC_EV_STARTED,
    MV_REC_EV_STOPPED, /* seconds and files */
    MV_REC_EV_SAVED,   /* the rolling buffer; seconds */
    MV_REC_EV_EMPTY,   /* the rolling buffer had nothing to save */
    MV_REC_EV_FULL,    /* too little room; seconds and files if it was recording */
    MV_REC_EV_FAILED   /* a file could not be written */
} mv_rec_event_t;

typedef struct {
    int recording;
    int seconds, files; /* written by this recording, or by the last one */
    int replaying;
    int replay_seconds; /* length of what a replay would play; 0: nothing */
    int held_seconds;   /* in the rolling buffer */
    unsigned event;     /* counts what follows */
    int result;         /* mv_rec_event_t */
    int result_seconds, result_files;
    unsigned dropped;   /* blocks lost because the disk could not keep up */
} mv_rec_status_t;

typedef struct {
    uint64_t free_floor; /* bytes to leave free; 0: 500 MB */
    int manual;          /* no thread: the caller runs mv_recorder_run (tests) */
} mv_rec_options_t;

typedef struct mv_recorder mv_recorder_t;

void mv_rec_defaults(mv_rec_cfg_t *cfg);
/* Files go to dir, which is made if its parent exists. Call signs for file names
 * come from <module_dir>/state/nodedb.txt. */
mv_recorder_t *mv_recorder_create(const char *dir, const char *module_dir,
                                  const mv_rec_options_t *options,
                                  void (*log)(const char *msg));
/* Finishes any file and joins the thread. */
void mv_recorder_destroy(mv_recorder_t *r);
/* One pass of the recorder's work; only with options.manual. */
void mv_recorder_run(mv_recorder_t *r);

/* audio */
void mv_recorder_block(mv_recorder_t *r, const mv_rec_block_t *block);
/* audio. Returns 0 if the previous settings are not yet taken; try again. */
int mv_recorder_configure(mv_recorder_t *r, const mv_rec_cfg_t *cfg);
/* audio. Start or stop the live recording. */
void mv_recorder_record(mv_recorder_t *r, int on);
/* audio. Save the rolling buffer to its own file. */
void mv_recorder_capture(mv_recorder_t *r);
/* audio. Start a replay, or stop the one playing. */
void mv_recorder_replay(mv_recorder_t *r);
void mv_recorder_replay_stop(mv_recorder_t *r);
int mv_recorder_replaying(mv_recorder_t *r);
/* audio. Fills up to frames of replay audio and returns how many. To be called
 * every block: when nothing is playing it clears what an earlier replay left. */
int mv_recorder_replay_read(mv_recorder_t *r, int16_t *mono, int frames);
/* audio */
void mv_recorder_status(mv_recorder_t *r, mv_rec_status_t *out);

#endif
