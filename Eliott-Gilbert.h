// Eliott-Gilbert.h
#ifndef ELIOTT_GILBERT_H
#define ELIOTT_GILBERT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

static double los_uniform(void) {
    double m = (double)RAND_MAX + 1.0;
    double hi = (double)rand();
    double lo = (double)rand();
    return (hi * m + lo) / (m * m);
}

typedef enum {
    STATE_G = 0,
    STATE_B = 1
} ChannelState;

typedef struct {
    double P[2][2];
    double err_prob[2];
    ChannelState state;
} GilbertElliottChannel;

// Wspólna konfiguracja kanału przekazywana z maina
typedef struct {
    bool is_bsc;
    double ber;
    double p;
    double r;
    double k;
    double h;
    size_t windowsize;
} ChannelConfig;

GilbertElliottChannel ge_init(ChannelConfig cfg);
void ge_transmit_bit(GilbertElliottChannel *ch, void *Frame, size_t frame_size);
ChannelConfig create_channel_config(bool is_bsc, double ber, double p, double r, double k, double h, size_t windowsize);
#endif