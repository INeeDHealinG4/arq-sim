#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ARQ.h"

#include "BSC.h"
#include "CRC.h"
#include "DetectionDecoder.h"
#include "Eliott-Gilbert.h"

// ============================================================
//  FUNKCJE WSPÓLNE
// ============================================================

// Liczy CRC z pierwszych "dlugosc" bajtów ramki i wpisuje je zaraz za nimi
static void dopisz_crc(FrameDynamic *ramka, size_t dlugosc, uint8_t crc_type) {
    uint8_t *bajty = (uint8_t *)ramka;

    switch (crc_type) {
        case CRC_TYPE_8: {
            uint8_t crc = calculate_crc8(bajty, dlugosc);
            memcpy(bajty + dlugosc, &crc, sizeof(crc));
            break;
        }
        case CRC_TYPE_16: {
            uint16_t crc = calculate_crc16(bajty, dlugosc);
            memcpy(bajty + dlugosc, &crc, sizeof(crc));
            break;
        }
        case CRC_TYPE_32:
        default: {
            uint32_t crc = calculate_crc32(bajty, dlugosc);
            memcpy(bajty + dlugosc, &crc, sizeof(crc));
            break;
        }
    }
}

// Tworzy ramkę: nagłówek, dane i CRC. Trzeba potem zrobić free().
FrameDynamic* create_frame(uint8_t type, uint16_t seq_number, const uint8_t *data, uint16_t len, uint8_t crc_type) {
    FrameDynamic *ramka = malloc(get_frame_total_size(len, crc_type));
    if (ramka == NULL) return NULL;

    ramka->preamble = FRAME_PREAMBLE;
    ramka->type = type;
    ramka->len = len;
    ramka->seq_number = seq_number;
    if (data != NULL && len > 0) memcpy(ramka->data, data, len);

    dopisz_crc(ramka, sizeof(FrameDynamic) + len, crc_type);
    return ramka;
}

// Kanał psuje bity: BSC albo Gilbert-Elliott, zależnie od konfiguracji
static void przeslij_przez_kanal(GilbertElliottChannel *kanal, ChannelConfig cfg, void *ramka, size_t rozmiar) {
    if (cfg.is_bsc) bsc(ramka, rozmiar, cfg.ber);
    else ge_transmit_bit(kanal, ramka, rozmiar);
}

static void zapisz(FILE *plik, const uint8_t *dane, size_t ile) {
    if (plik) fwrite(dane, 1, ile, plik);
}

// Rzadki przypadek: zepsuta odpowiedź przeszła CRC i wygląda jak ACK, więc odbiornik
// nie ma ramki. Wpisujemy zera, żeby program się nie zawiesił (wyjdzie jako błędna).
static void zapisz_zera(FILE *plik, uint8_t *bufor, size_t ile) {
    memset(bufor, 0, ile);
    zapisz(plik, bufor, ile);
}

// ============================================================
//  STOP-AND-WAIT
//  Jedna ramka, czekamy na ACK, dopiero potem następna.
// ============================================================

// Wysyła jedną ramkę i odbiera odpowiedź. Zwraca true, jak przyszedł dobry ACK.
static bool sw_wyslij_i_czekaj(GilbertElliottChannel *kanal, ChannelConfig cfg,
                               FrameDynamic *ramka, size_t rozmiar, uint16_t seq,
                               uint16_t *rx_oczekiwany, FILE *out_file,
                               uint8_t crc_type, ArqStats *stats) {
    stats->frames_sent++;
    przeslij_przez_kanal(kanal, cfg, ramka, rozmiar);

    FrameDynamic *odp = receiver_process(ramka, rozmiar, rx_oczekiwany, out_file, crc_type);
    if (odp == NULL) return false;
    if (odp->type == FRAME_TYPE_NACK) stats->corrupted_data_frames++;

    size_t rozmiar_odp = get_frame_total_size(0, crc_type);
    przeslij_przez_kanal(kanal, cfg, odp, rozmiar_odp);

    bool dobry_ack = verify_frame(odp, crc_type, rozmiar_odp) &&
                     odp->type == FRAME_TYPE_ACK &&
                     odp->seq_number == seq;
    if (!dobry_ack) {
        if (odp->type == FRAME_TYPE_ACK) stats->corrupted_ack_frames++;
        printf("  [NADAJNIK] Brak poprawnego ACK dla seq=%u -> retransmisja\n", seq);
        stats->retransmissions++;
    }

    free(odp);
    return dobry_ack;
}

ArqStats Stop_And_Wait(FILE *in_file, FILE *out_file, size_t payload_size, uint8_t crc_type, ChannelConfig ch_cfg) {
    ArqStats stats = {0, 0, 0, 0};

    uint8_t *bufor = malloc(payload_size);
    if (bufor == NULL) {
        printf("Blad alokacji bufora w Stop_And_Wait\n");
        return stats;
    }

    GilbertElliottChannel kanal = ge_init(ch_cfg);
    uint16_t tx_seq = 0;          // numer ramki u nadajnika
    uint16_t rx_oczekiwany = 0;   // na jaki numer czeka odbiornik
    size_t ile;

    while ((ile = fread(bufor, 1, payload_size, in_file)) > 0) {
        size_t rozmiar = get_frame_total_size((uint16_t)ile, crc_type);
        bool potwierdzona = false;

        while (!potwierdzona) {
            FrameDynamic *ramka = create_frame(FRAME_TYPE_DATA, tx_seq, bufor, (uint16_t)ile, crc_type);
            if (ramka == NULL) {
                printf("Blad alokacji ramki nr %u\n", tx_seq);
                free(bufor);
                return stats;
            }
            potwierdzona = sw_wyslij_i_czekaj(&kanal, ch_cfg, ramka, rozmiar, tx_seq,
                                              &rx_oczekiwany, out_file, crc_type, &stats);
            free(ramka);
        }

        // odbiornik nie przesunął numeru, czyli ACK był fałszywy
        if (rx_oczekiwany == tx_seq) {
            zapisz_zera(out_file, bufor, ile);
            rx_oczekiwany++;
        }
        tx_seq++;
    }

    free(bufor);
    return stats;
}

// ============================================================
//  SELECTIVE REPEAT
//  Wysyłamy całe okno, powtarzamy tylko ramki bez ACK.
//  Miejsce ramki nr n w buforach to zawsze n % win.
// ============================================================

typedef struct {
    uint8_t *dane;     // dane ramek z okna
    uint16_t *dlugosc;
    bool *acked;       // która ramka jest już potwierdzona
    size_t base;       // najstarsza niepotwierdzona ramka
    size_t next;       // pierwsza ramka jeszcze niewczytana z pliku
    bool koniec_pliku;
} NadajnikSR;

typedef struct {
    uint8_t *dane;     // ramki, które przyszły nie po kolei
    uint16_t *dlugosc;
    bool *odebrana;
    size_t base;       // na tę ramkę czekamy
} OdbiornikSR;

typedef struct {
    FrameDynamic **ramki;       // ramki DATA "w drodze"
    FrameDynamic **odpowiedzi;  // ACK / NACK "w drodze"
    bool *to_ack;               // czy odpowiedź to był ACK (do statystyk)
} Lacze;

typedef struct {
    size_t win;
    size_t payload_size;
    uint8_t crc_type;
    ChannelConfig cfg;
    GilbertElliottChannel kanal;
    FILE *in_file;
    FILE *out_file;
    ArqStats stats;
    NadajnikSR tx;
    OdbiornikSR rx;
    Lacze lacze;
} SR;

static bool sr_przydziel_pamiec(SR *sr) {
    size_t win = sr->win;
    sr->tx.dane = malloc(win * sr->payload_size);
    sr->tx.dlugosc = malloc(win * sizeof(uint16_t));
    sr->tx.acked = malloc(win * sizeof(bool));
    sr->rx.dane = malloc(win * sr->payload_size);
    sr->rx.dlugosc = malloc(win * sizeof(uint16_t));
    sr->rx.odebrana = calloc(win, sizeof(bool));
    sr->lacze.ramki = calloc(win, sizeof(FrameDynamic *));
    sr->lacze.odpowiedzi = calloc(win, sizeof(FrameDynamic *));
    sr->lacze.to_ack = calloc(win, sizeof(bool));

    return sr->tx.dane && sr->tx.dlugosc && sr->tx.acked &&
           sr->rx.dane && sr->rx.dlugosc && sr->rx.odebrana &&
           sr->lacze.ramki && sr->lacze.odpowiedzi && sr->lacze.to_ack;
}

static void sr_zwolnij_pamiec(SR *sr) {
    for (size_t i = 0; i < sr->win; i++) {
        if (sr->lacze.ramki) free(sr->lacze.ramki[i]);
        if (sr->lacze.odpowiedzi) free(sr->lacze.odpowiedzi[i]);
    }
    free(sr->tx.dane);
    free(sr->tx.dlugosc);
    free(sr->tx.acked);
    free(sr->rx.dane);
    free(sr->rx.dlugosc);
    free(sr->rx.odebrana);
    free(sr->lacze.ramki);
    free(sr->lacze.odpowiedzi);
    free(sr->lacze.to_ack);
}

// Krok 1: dobieramy ramki z pliku, aż okno będzie pełne
static void sr_dobierz_z_pliku(SR *sr) {
    NadajnikSR *tx = &sr->tx;

    while (!tx->koniec_pliku && tx->next - tx->base < sr->win) {
        size_t s = tx->next % sr->win;
        size_t ile = fread(tx->dane + s * sr->payload_size, 1, sr->payload_size, sr->in_file);
        if (ile == 0) {
            tx->koniec_pliku = true;
            return;
        }
        tx->dlugosc[s] = (uint16_t)ile;
        tx->acked[s] = false;
        tx->next++;
    }
}

// Krok 2: nadajnik wysyła wszystkie niepotwierdzone ramki z okna
static bool sr_wyslij_okno(SR *sr) {
    for (size_t n = sr->tx.base; n < sr->tx.next; n++) {
        size_t s = n % sr->win;
        if (sr->tx.acked[s]) continue;

        uint16_t seq = (uint16_t)n;
        uint16_t len = sr->tx.dlugosc[s];
        FrameDynamic *ramka = create_frame(FRAME_TYPE_DATA, seq,
                                           sr->tx.dane + s * sr->payload_size, len, sr->crc_type);
        if (ramka == NULL) {
            printf("Blad alokacji ramki nr %u\n", seq);
            return false;
        }

        sr->stats.frames_sent++;
        printf("  [NADAJNIK SR] Wysylam seq=%u\n", seq);
        przeslij_przez_kanal(&sr->kanal, sr->cfg, ramka, get_frame_total_size(len, sr->crc_type));
        sr->lacze.ramki[s] = ramka;
    }
    return true;
}

// Odbiornik zapisuje do pliku wszystko, co ma już po kolei
static void sr_oddaj_po_kolei(SR *sr) {
    OdbiornikSR *rx = &sr->rx;

    while (rx->odebrana[rx->base % sr->win]) {
        size_t s = rx->base % sr->win;
        zapisz(sr->out_file, rx->dane + s * sr->payload_size, rx->dlugosc[s]);
        rx->odebrana[s] = false;
        rx->base++;
    }
}

// Odbiornik obsługuje jedną ramkę i zwraca odpowiedź (ACK, NACK albo nic)
static FrameDynamic* sr_odbierz_ramke(SR *sr, const FrameDynamic *ramka, size_t rozmiar) {
    OdbiornikSR *rx = &sr->rx;

    // złe CRC: NACK z numerem ramki, na którą czekamy (zepsutej ramce nie ufamy)
    if (!verify_frame(ramka, sr->crc_type, rozmiar)) {
        sr->stats.corrupted_data_frames++;
        printf("  [ODBIORNIK SR] Blad CRC! Odsylam NACK (czekam na seq=%u)\n", (uint16_t)rx->base);
        return create_frame(FRAME_TYPE_NACK, (uint16_t)rx->base, NULL, 0, sr->crc_type);
    }
    if (ramka->type != FRAME_TYPE_DATA || ramka->len > sr->payload_size) return NULL;

    // o ile ramka jest do przodu od początku okna i o ile do tyłu
    uint16_t do_przodu = (uint16_t)(ramka->seq_number - (uint16_t)rx->base);
    uint16_t do_tylu = (uint16_t)((uint16_t)rx->base - ramka->seq_number);

    if (do_przodu < sr->win) {
        size_t s = (rx->base + do_przodu) % sr->win;
        if (!rx->odebrana[s]) {
            memcpy(rx->dane + s * sr->payload_size, ramka->data, ramka->len);
            rx->dlugosc[s] = ramka->len;
            rx->odebrana[s] = true;
        }
        printf("  [ODBIORNIK SR] Odebrano seq=%u (%u B). Odsylam ACK.\n", ramka->seq_number, ramka->len);
        FrameDynamic *ack = create_frame(FRAME_TYPE_ACK, ramka->seq_number, NULL, 0, sr->crc_type);
        sr_oddaj_po_kolei(sr);
        return ack;
    }

    if (do_tylu >= 1 && do_tylu <= 32767) {
        printf("  [ODBIORNIK SR] Duplikat seq=%u. Ponawiam ACK.\n", ramka->seq_number);
        return create_frame(FRAME_TYPE_ACK, ramka->seq_number, NULL, 0, sr->crc_type);
    }
    return NULL;
}

// Krok 3: odbiornik bierze wszystko, co przyszło, i odsyła odpowiedzi
static void sr_odbierz_okno(SR *sr) {
    size_t rozmiar_odp = get_frame_total_size(0, sr->crc_type);

    for (size_t n = sr->tx.base; n < sr->tx.next; n++) {
        size_t s = n % sr->win;
        FrameDynamic *ramka = sr->lacze.ramki[s];
        if (ramka == NULL) continue;

        size_t rozmiar = get_frame_total_size(sr->tx.dlugosc[s], sr->crc_type);
        FrameDynamic *odp = sr_odbierz_ramke(sr, ramka, rozmiar);
        free(ramka);
        sr->lacze.ramki[s] = NULL;

        if (odp != NULL) {
            sr->lacze.to_ack[s] = (odp->type == FRAME_TYPE_ACK);
            przeslij_przez_kanal(&sr->kanal, sr->cfg, odp, rozmiar_odp);
        }
        sr->lacze.odpowiedzi[s] = odp;
    }
}

// Krok 4: nadajnik sprawdza, które ramki dostały ACK
static void sr_sprawdz_odpowiedzi(SR *sr) {
    size_t rozmiar_odp = get_frame_total_size(0, sr->crc_type);

    for (size_t n = sr->tx.base; n < sr->tx.next; n++) {
        size_t s = n % sr->win;
        if (sr->tx.acked[s]) continue;

        uint16_t seq = (uint16_t)n;
        FrameDynamic *odp = sr->lacze.odpowiedzi[s];
        if (odp != NULL) {
            bool cala = verify_frame(odp, sr->crc_type, rozmiar_odp);
            if (!cala && sr->lacze.to_ack[s]) sr->stats.corrupted_ack_frames++;
            if (cala && odp->type == FRAME_TYPE_ACK && odp->seq_number == seq) {
                sr->tx.acked[s] = true;
            }
            free(odp);
            sr->lacze.odpowiedzi[s] = NULL;
        }

        if (!sr->tx.acked[s]) {
            sr->stats.retransmissions++;
            printf("  [NADAJNIK SR] Brak poprawnego ACK dla seq=%u -> retransmisja\n", seq);
        }
    }
}

// Krok 5: przesuwamy okno nadajnika
static void sr_przesun_okno(SR *sr) {
    NadajnikSR *tx = &sr->tx;
    OdbiornikSR *rx = &sr->rx;

    while (tx->base < tx->next && tx->acked[tx->base % sr->win]) tx->base++;

    while (rx->base < tx->base) {
        size_t s = rx->base % sr->win;
        uint8_t *miejsce = rx->dane + s * sr->payload_size;
        if (rx->odebrana[s]) zapisz(sr->out_file, miejsce, rx->dlugosc[s]);
        else zapisz_zera(sr->out_file, miejsce, tx->dlugosc[s]);
        rx->odebrana[s] = false;
        rx->base++;
    }
}

ArqStats Selective_Repeat(FILE *in_file, FILE *out_file, size_t payload_size,
                          size_t window_size, uint8_t crc_type, ChannelConfig ch_cfg) {
    SR sr = {0};
    if (in_file == NULL || payload_size == 0 || payload_size > UINT16_MAX) return sr.stats;

    // okno musi być mniejsze niż połowa zakresu numerów (16 bitów)
    sr.win = (window_size == 0) ? 1 : window_size;
    if (sr.win > 32767) sr.win = 32767;
    sr.payload_size = payload_size;
    sr.crc_type = crc_type;
    sr.cfg = ch_cfg;
    sr.in_file = in_file;
    sr.out_file = out_file;

    if (!sr_przydziel_pamiec(&sr)) {
        printf("Blad alokacji buforow w Selective_Repeat\n");
        sr_zwolnij_pamiec(&sr);
        return sr.stats;
    }
    sr.kanal = ge_init(ch_cfg);

    while (true) {
        sr_dobierz_z_pliku(&sr);
        if (sr.tx.base == sr.tx.next) break;   // nic więcej do wysłania

        if (!sr_wyslij_okno(&sr)) break;
        sr_odbierz_okno(&sr);
        sr_sprawdz_odpowiedzi(&sr);
        sr_przesun_okno(&sr);
    }

    sr_zwolnij_pamiec(&sr);
    return sr.stats;
}

// ============================================================
//  GO-BACK-N
//  Okno jak wyżej, ale po błędzie cofamy się i wysyłamy od nowa
//  wszystko od najstarszej niepotwierdzonej ramki.
// ============================================================

typedef struct {
    size_t win;
    uint8_t **dane;          // dane z okna, na wypadek retransmisji
    uint16_t *dlugosc;
    size_t base;             // najstarsza ramka bez ACK
    size_t next;             // następna do wysłania
    size_t wczytane;         // ile ramek wzięliśmy już z pliku
    size_t timer;            // liczy obroty pętli, bo nie mamy prawdziwego czasu
    bool koniec_pliku;
    uint16_t rx_oczekiwany;  // na jaki numer czeka odbiornik
} GBN;

static void gbn_zwolnij_pamiec(GBN *g) {
    for (size_t i = 0; g->dane && i < g->win; i++) free(g->dane[i]);
    free(g->dane);
    free(g->dlugosc);
}

static bool gbn_przydziel_pamiec(GBN *g, size_t payload_size) {
    g->dane = calloc(g->win, sizeof(uint8_t *));
    g->dlugosc = malloc(g->win * sizeof(uint16_t));
    if (!g->dane || !g->dlugosc) return false;

    for (size_t i = 0; i < g->win; i++) {
        g->dane[i] = malloc(payload_size);
        if (!g->dane[i]) return false;
    }
    return true;
}

// Jeśli następna ramka jest nowa (nie retransmisja), bierzemy ją z pliku
static void gbn_dobierz_z_pliku(GBN *g, FILE *in_file, size_t payload_size) {
    if (g->next != g->wczytane || g->koniec_pliku) return;

    size_t s = g->next % g->win;
    size_t ile = fread(g->dane[s], 1, payload_size, in_file);
    if (ile == 0) {
        g->koniec_pliku = true;
    } else {
        g->dlugosc[s] = (uint16_t)ile;
        g->wczytane++;
    }
}

// Fałszywy ACK przeskoczył ramki, których odbiornik nie ma: wpisujemy za nie zera
static void gbn_uzupelnij_braki(GBN *g, FILE *out_file) {
    uint16_t brakuje = (uint16_t)((uint16_t)g->base - g->rx_oczekiwany);

    while (brakuje >= 1 && brakuje <= 32767) {
        size_t s = (g->base - brakuje) % g->win;
        zapisz_zera(out_file, g->dane[s], g->dlugosc[s]);
        g->rx_oczekiwany++;
        brakuje--;
    }
}

// Nadajnik czyta odpowiedź. ACK potwierdza też wszystkie wcześniejsze ramki.
static void gbn_obsluz_odpowiedz(GBN *g, const FrameDynamic *odp, size_t rozmiar,
                                 uint8_t crc_type, FILE *out_file, ArqStats *stats) {
    bool cala = verify_frame(odp, crc_type, rozmiar);
    uint16_t do_przodu = (uint16_t)(odp->seq_number - (uint16_t)g->base);

    if (cala && odp->type == FRAME_TYPE_ACK && do_przodu <= g->next - g->base) {
        g->base += (size_t)do_przodu + 1;
        g->timer = 0;
        gbn_uzupelnij_braki(g, out_file);
    } else if (!cala) {
        stats->corrupted_ack_frames++;
    }
}

// Wysyła ramkę numer "next" i od razu obsługuje odpowiedź odbiornika
static void gbn_wyslij_ramke(GBN *g, GilbertElliottChannel *kanal, ChannelConfig cfg,
                             uint8_t crc_type, FILE *out_file, ArqStats *stats) {
    size_t s = g->next % g->win;
    size_t rozmiar = get_frame_total_size(g->dlugosc[s], crc_type);
    FrameDynamic *ramka = create_frame(FRAME_TYPE_DATA, (uint16_t)g->next, g->dane[s], g->dlugosc[s], crc_type);
    if (ramka == NULL) return;

    stats->frames_sent++;
    przeslij_przez_kanal(kanal, cfg, ramka, rozmiar);
    FrameDynamic *odp = receiver_process(ramka, rozmiar, &g->rx_oczekiwany, out_file, crc_type);
    free(ramka);

    if (odp != NULL) {
        if (odp->type == FRAME_TYPE_NACK) stats->corrupted_data_frames++;

        size_t rozmiar_odp = get_frame_total_size(0, crc_type);
        przeslij_przez_kanal(kanal, cfg, odp, rozmiar_odp);
        gbn_obsluz_odpowiedz(g, odp, rozmiar_odp, crc_type, out_file, stats);
        free(odp);
    }

    if (g->base == g->next) g->timer = 0;
    g->next++;
}

// Jak najstarsza ramka czeka za długo, cofamy się do base
static void gbn_sprawdz_timeout(GBN *g, ArqStats *stats) {
    if (g->base >= g->next) return;

    g->timer++;
    if (g->timer >= g->win + 2) {
        stats->retransmissions += g->next - g->base;
        g->next = g->base;
        g->timer = 0;
    }
}

ArqStats Go_Back_N(FILE *in_file, FILE *out_file, size_t payload_size, uint8_t crc_type, ChannelConfig ch_cfg) {
    ArqStats stats = {0, 0, 0, 0};
    GBN g = {0};

    g.win = ch_cfg.windowsize;
    if (g.win == 0) g.win = 1;
    if (g.win > 32767) g.win = 32767;

    if (!gbn_przydziel_pamiec(&g, payload_size)) {
        printf("Blad alokacji buforow w Go_Back_N\n");
        gbn_zwolnij_pamiec(&g);
        return stats;
    }
    GilbertElliottChannel kanal = ge_init(ch_cfg);

    while (!g.koniec_pliku || g.base < g.wczytane) {
        // w oknie jest miejsce, więc wysyłamy jedną ramkę
        if (g.next - g.base < g.win) {
            gbn_dobierz_z_pliku(&g, in_file, payload_size);
            if (g.next < g.wczytane) {
                gbn_wyslij_ramke(&g, &kanal, ch_cfg, crc_type, out_file, &stats);
            }
        }
        gbn_sprawdz_timeout(&g, &stats);
    }

    gbn_zwolnij_pamiec(&g);
    return stats;
}

// ============================================================
//  PORÓWNANIE PLIKÓW
//  Liczy, w ilu kawałkach plik wyjściowy różni się od wejściowego.
// ============================================================

TransmissionStats compare_files_by_frames(FILE *in_file, FILE *out_file, size_t payload_size) {
    TransmissionStats stats = {0, 0, 0, 0};
    if (in_file == NULL || out_file == NULL || payload_size == 0) return stats;

    rewind(in_file);
    rewind(out_file);

    uint8_t *wej = malloc(payload_size);
    uint8_t *wyj = malloc(payload_size);

    while (wej != NULL && wyj != NULL) {
        size_t ile_wej = fread(wej, 1, payload_size, in_file);
        size_t ile_wyj = fread(wyj, 1, payload_size, out_file);
        if (ile_wej == 0 && ile_wyj == 0) break;

        stats.frames_sent++;
        if (ile_wej == ile_wyj && memcmp(wej, wyj, ile_wej) == 0) stats.frames_valid++;
        else stats.frames_corrupted++;
    }

    free(wej);
    free(wyj);
    return stats;
}