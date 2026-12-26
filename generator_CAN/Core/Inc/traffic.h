#ifndef TRAFFIC_H
#define TRAFFIC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * What the generator sends (frame plan) and when it sends it (pacing).
 *
 * No HAL here: this file also compiles on a PC, see tests/test_traffic.c.
 * hil/can_plan.py in the BusAnalizerII repository predicts the same frames;
 * change both together.
 */

typedef enum
{
    TRAFFIC_PACE_STRESS = 0,   /* 1..99 % of 4300 frame/s, 100 = maximum   */
    TRAFFIC_PACE_RATE,         /* exact frames per second                  */
    TRAFFIC_PACE_BURST         /* N frames back to back, then an idle gap  */
} TrafficPace;

typedef enum
{
    TRAFFIC_FRAME_CLASSIC = 0,
    TRAFFIC_FRAME_FD,          /* CAN FD without bit rate switch */
    TRAFFIC_FRAME_BRS,         /* CAN FD with bit rate switch    */
    TRAFFIC_FRAME_MIX,         /* FD bus: classic, FD, FD+BRS in turn;
                                  classic bus: data, remote in turn */
    TRAFFIC_FRAME_REMOTE       /* classic remote frame, carries no data */
} TrafficFrameKind;

typedef enum
{
    TRAFFIC_DATA_COUNT = 0,    /* (counter + byte index) & 0xFF */
    TRAFFIC_DATA_RANDOM,       /* pseudo random, repeatable     */
    TRAFFIC_DATA_FIXED         /* one byte value                */
} TrafficData;

typedef enum
{
    TRAFFIC_ESI_OFF = 0,
    TRAFFIC_ESI_ON,            /* CAN FD frames marked "sender is error passive" */
    TRAFFIC_ESI_MIX            /* without and with the mark in turn              */
} TrafficEsi;

typedef struct
{
    /* pacing */
    TrafficPace pace;
    uint32_t stress_percent;   /* 1..100 */
    uint32_t rate_fps;
    uint32_t burst_frames;
    uint32_t gap_min_us;       /* idle time after the last frame ended */
    uint32_t gap_max_us;       /* > min: random gap in this range      */

    /* frame plan */
    uint8_t bus_fd;            /* the bus is configured for CAN FD */
    uint8_t id_extended;
    uint32_t id_first;
    uint32_t id_last;
    uint8_t id_mix;            /* each ID as 11-bit, then a 29-bit frame     */
    uint32_t id_ext_first;     /* id_mix: 29-bit ID that belongs to id_first */
    uint8_t len_first;         /* index into the CAN FD length table */
    uint8_t len_last;
    TrafficFrameKind frame;
    TrafficData data;
    uint8_t data_byte;
    TrafficEsi esi;

    /* bus errors made on purpose: every n-th frame, 0 = never */
    uint32_t disturb_every;
    uint32_t disturb_total;    /* stop after this many, 0 = no limit */
    uint32_t disturb_shift_ns; /* start the error this much later */

    uint32_t count;            /* frames per run, 0 = no limit */
} TrafficConfig;

typedef struct
{
    uint32_t id;
    uint8_t extended;
    uint8_t fd;
    uint8_t brs;
    uint8_t remote;
    uint8_t esi;
    uint8_t dlc;               /* 0..15; remote: the length asked for */
    uint8_t length;            /* data bytes, 0 in a remote frame */
    uint8_t data[64];
} TrafficFrame;

typedef enum
{
    TRAFFIC_CMD_UNKNOWN = 0,   /* not a traffic command                    */
    TRAFFIC_CMD_INVALID,       /* traffic command with bad arguments       */
    TRAFFIC_CMD_PACE,          /* pacing changed, counter keeps running    */
    TRAFFIC_CMD_PLAN,          /* frame plan changed: restart at counter 0 */
    TRAFFIC_CMD_START,
    TRAFFIC_CMD_STOP
} TrafficCommand;

typedef enum
{
    TRAFFIC_STOPPED = 0,
    TRAFFIC_RUNNING,
    TRAFFIC_DONE               /* count reached */
} TrafficState;

/* Defaults after reset and after every "can ..." mode command (plan part). */
void Traffic_DefaultPace(TrafficConfig *config);
void Traffic_DefaultPlan(TrafficConfig *config, uint8_t bus_fd);

/* Parse one lower-case command line. config is changed only when the return
 * value is TRAFFIC_CMD_PACE or TRAFFIC_CMD_PLAN; on TRAFFIC_CMD_INVALID
 * *usage points to the expected syntax. */
TrafficCommand Traffic_Parse(const char *line,
                             TrafficConfig *config,
                             const char **usage);

int Traffic_Describe(const TrafficConfig *config, TrafficState state,
                     char *text, size_t size);

/* Frame number <counter> of the plan. Bytes 0..3 hold the counter (little
 * endian), as many of them as fit in the frame. */
void Traffic_BuildFrame(const TrafficConfig *config,
                        uint32_t counter,
                        TrafficFrame *frame);

/* Is frame number <counter> to be destroyed once on the bus? The controller
 * then sends it again, so receivers still get every frame exactly once. */
uint8_t Traffic_IsDisturbed(const TrafficConfig *config, uint32_t counter);

/* Counter of a received frame. Frames shorter than 4 bytes carry only its low
 * bytes; the rest comes from the expected value. */
uint32_t Traffic_CounterFromData(const uint8_t *data,
                                 uint32_t length,
                                 uint32_t expected);

/* A remote frame has no data and so no counter: the first frame of the plan
 * from <expected> on that looks the same, or <expected> when none does. */
uint32_t Traffic_CounterFromRemote(const TrafficConfig *config,
                                   uint32_t id,
                                   uint8_t extended,
                                   uint32_t dlc,
                                   uint32_t expected);

/* CAN FD lengths: DLC code 0..15 and bytes. False: no frame has this length. */
uint32_t Traffic_DlcToLength(uint32_t dlc);
uint8_t Traffic_LengthToDlc(uint32_t length, uint8_t *dlc);

/* 500us, 20ms, 1s, up to 60s. The unit is required. */
uint8_t Traffic_ParseTime(const char *text, uint32_t *us);

/* Longest payload of the plan in bytes. */
uint32_t Traffic_MaxLength(const TrafficConfig *config);
uint32_t Traffic_StressFps(uint32_t percent);

/* ---- pacing ---- */
typedef struct
{
    uint64_t due_ns;           /* RATE and STRESS: next frame            */
    uint64_t idle_since_ns;    /* BURST: when the bus went idle          */
    uint32_t gap_us;           /* BURST: gap chosen for this pause       */
    uint32_t burst_left;
    uint32_t random;
    uint8_t idle;
} TrafficPacer;

void Traffic_PacerReset(TrafficPacer *pacer,
                        const TrafficConfig *config,
                        uint64_t now_ns);

/* How many frames may be queued now. tx_idle: nothing pending in FDCAN1. */
uint32_t Traffic_PacerAllowed(TrafficPacer *pacer,
                              const TrafficConfig *config,
                              uint64_t now_ns,
                              uint8_t tx_idle);

void Traffic_PacerQueued(TrafficPacer *pacer,
                         const TrafficConfig *config,
                         uint64_t now_ns);

#ifdef __cplusplus
}
#endif

#endif /* TRAFFIC_H */
