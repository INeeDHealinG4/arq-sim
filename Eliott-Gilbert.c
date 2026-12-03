#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include "Eliott-Gilbert.h"




// Helper zwracający liczbę z przedziału [0.0, 1.0)
static inline double rand_uniform(void) {
    return (double)rand() / ((double)RAND_MAX + 1.0);
}

// 1. Inicjalizacja macierzy i losowanie stanu początkowego z rozkładu stacjonarnego
GilbertElliottChannel ge_init(ChannelConfig cfg) {
    GilbertElliottChannel ch;
    ch.P[STATE_G][STATE_G] = 1.0 - cfg.p;
    ch.P[STATE_G][STATE_B] = cfg.p;
    ch.P[STATE_B][STATE_G] = cfg.r;
    ch.P[STATE_B][STATE_B] = 1.0 - cfg.r;

    ch.err_prob[STATE_G] = cfg.k;
    ch.err_prob[STATE_B] = 1.0 - cfg.h;

    double pi_G = ch.P[STATE_B][STATE_G] / (ch.P[STATE_G][STATE_B] + ch.P[STATE_B][STATE_G]);
    ch.state = (rand_uniform() < pi_G) ? STATE_G : STATE_B;

    return ch;
}

// 2. Przetworzenie pojedynczego bitu z użyciem macierzy P
void ge_transmit_bit(GilbertElliottChannel *ch, void *Frame, size_t frame_size) {
    // Wybór kolejnego stanu na podstawie wiersza P[ch->state]

    uint8_t *Eliott_Gilbert_frame = (uint8_t *)Frame;
    for (size_t i = 0; i < frame_size; i++) {
        for (int bit = 0; bit < 8; bit++) {
            //zmienia sie dla kazdego bitu
            if (rand_uniform() < ch->P[ch->state][STATE_G]) {
                ch->state = STATE_G;
            } else {
                ch->state = STATE_B;
            }

            if (rand_uniform() < ch->err_prob[ch->state]) {
                Eliott_Gilbert_frame[i] ^= (1 << bit);
            }
        }
    }
}

// p - prawdopodobieństwo przejścia G -> B (wybuch zakłócenia; średni odstęp = 1/p bitów)
// r - prawdopodobieństwo powrotu B -> G (ustąpienie zakłócenia; średnia długość paczki = 1/r bitów)
// k - prawdopodobieństwo błędu bitowego w stanie dobrym (STATE_G)
// h - prawdopodobieństwo poprawnego odbioru w stanie złym (STATE_B); błąd = 1 - h

ChannelConfig create_channel_config(bool is_bsc, double ber, double p, double r, double k, double h, size_t windowsize) {
    return (ChannelConfig){
        .is_bsc = is_bsc,
        .ber = ber,
        .p = p,
        .r = r,
        .k = k,
        .h = h,
        .windowsize = windowsize
    };
}