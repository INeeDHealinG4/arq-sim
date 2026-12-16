#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ARQ.h"

#include "BSC.h"
#include "CRC.h"
#include "DetectionDecoder.h"
#include "Eliott-Gilbert.h"

FrameDynamic* create_frame(uint8_t type, uint16_t seq_number, const uint8_t *data, uint16_t len, uint8_t crc_type) {

    size_t crc_size = get_crc_size(crc_type);
    size_t header_and_payload_size = sizeof(FrameDynamic) + len;
    size_t total_size = header_and_payload_size + crc_size;

    FrameDynamic *f1 = (FrameDynamic *)malloc(total_size);
    if (f1 == NULL) {
        return NULL;
    }

    f1->preamble = FRAME_PREAMBLE;
    f1->type = type;
    f1->len = len;
    f1->seq_number = seq_number;

    if (data != NULL && len > 0) {
        memcpy(f1->data, data, len);
    }

    // Wskaźnik dokładnie za polem payload
    uint8_t *crc_ptr = f1->data + len;

    switch (crc_type) {
        case CRC_TYPE_8: {
            uint8_t crc = calculate_crc8((uint8_t *)f1, header_and_payload_size);
            memcpy(crc_ptr, &crc, sizeof(crc));
            break;
        }
        case CRC_TYPE_16: {
            uint16_t crc = calculate_crc16((uint8_t *)f1, header_and_payload_size);
            memcpy(crc_ptr, &crc, sizeof(crc));
            break;
        }
        case CRC_TYPE_32:
        default: {
            uint32_t crc = calculate_crc32((uint8_t *)f1, header_and_payload_size);
            memcpy(crc_ptr, &crc, sizeof(crc));
            break;
        }
    }

    return f1;
}
ArqStats Stop_And_Wait(FILE *in_file, FILE *out_file, size_t payload_size, uint8_t crc_type, ChannelConfig ch_cfg){
    ArqStats stats = {0, 0, 0, 0};

    unsigned char *buffer = (unsigned char *)malloc(payload_size);
    if (buffer == NULL) {
        printf("Blad alokacji bufora w Stop_And_Wait\n");
        return stats;
    }

    size_t bytes_read = 0;
    uint16_t tx_seq = 0;
    uint16_t rx_expected_seq = 0;


    GilbertElliottChannel ch=ge_init(ch_cfg);

    while ((bytes_read = fread(buffer, 1, payload_size, in_file)) > 0) {
        size_t data_frame_size = get_frame_total_size((uint16_t)bytes_read, crc_type);
        bool ack_received = false;

        while (!ack_received) {
            FrameDynamic *tx_frame = create_frame(FRAME_TYPE_DATA, tx_seq, buffer, (uint16_t)bytes_read, crc_type);
            if (tx_frame == NULL) {
                printf("Blad alokacji ramki nr %u\n", tx_seq);
                free(buffer);
                return stats;
            }

            stats.frames_sent++;

            if (ch_cfg.is_bsc==true) {
                // 1. Transmisja ramki z danymi przez kanał BSC
                bsc(tx_frame, data_frame_size, ch_cfg.ber);
            }else {
                ge_transmit_bit(&ch, tx_frame, data_frame_size);
            }

            // 2. Odbiór i weryfikacja po stronie odbiornika
            FrameDynamic *response = receiver_process(tx_frame, data_frame_size, &rx_expected_seq, out_file, crc_type);
            free(tx_frame);

            if (response != NULL) {
                if (response->type == FRAME_TYPE_NACK) {
                    stats.corrupted_data_frames++;
                }

                size_t resp_size = get_frame_total_size(0, crc_type);

                if (ch_cfg.is_bsc) {
                    bsc(response, resp_size, ch_cfg.ber);
                } else {
                    ge_transmit_bit(&ch, response, resp_size);
                }

                // 4. Weryfikacja odpowiedzi po stronie nadajnika
                if (verify_frame(response, crc_type, resp_size) &&
                    response->type == FRAME_TYPE_ACK &&
                    response->seq_number == tx_seq) {
                    ack_received = true;
                    } else {
                        if (response->type == FRAME_TYPE_ACK) {
                            stats.corrupted_ack_frames++;
                        }
                        printf("  [NADAJNIK] Brak poprawnego ACK dla seq=%u -> retransmisja\n", tx_seq);
                        stats.retransmissions++;
                    }

                free(response);
            }
        }

        // Falszywy ACK (przeklamanie przeszlo CRC): nadajnik idzie dalej, a odbiornik
        // nie ma tej ramki. Zapisujemy zera i synchronizujemy, zeby nie zawiesic symulacji.
        if (rx_expected_seq == tx_seq) {
            memset(buffer, 0, bytes_read);
            if (out_file) fwrite(buffer, 1, bytes_read, out_file);
            rx_expected_seq++;
        }

        tx_seq++;
    }

    free(buffer);
    return stats;
}

ArqStats Selective_Repeat(FILE *in_file, FILE *out_file, size_t payload_size,
                          size_t window_size, uint8_t crc_type, ChannelConfig ch_cfg) {
    ArqStats stats = {0, 0, 0, 0};
    if (in_file == NULL || payload_size == 0 || payload_size > UINT16_MAX) return stats;

    // Okno SR musi byc mniejsze niz polowa przestrzeni numerow sekwencyjnych
    size_t win = (window_size == 0) ? 1 : window_size;
    if (win > 32767) win = 32767;

    // Bufory nadajnika
    uint8_t *tx_buf = malloc(win * payload_size);
    uint16_t *tx_len = malloc(win * sizeof(uint16_t));
    bool *acked = malloc(win * sizeof(bool));
    // Bufory odbiornika (osobne - odbiornik widzi tylko to, co przyszlo z kanalu)
    uint8_t *rx_buf = malloc(win * payload_size);
    uint16_t *rx_len = malloc(win * sizeof(uint16_t));
    bool *rx_got = calloc(win, sizeof(bool));
    if (!tx_buf || !tx_len || !acked || !rx_buf || !rx_len || !rx_got) {
        printf("Blad alokacji buforow w Selective_Repeat\n");
        goto cleanup;
    }

    GilbertElliottChannel ch = ge_init(ch_cfg);
    size_t resp_size = get_frame_total_size(0, crc_type);

    // Liczniki ramek sa pelne (size_t); w ramce leci tylko 16 mlodszych bitow.
    // Sloty buforow liczymy z licznikow pelnych, wiec przepelnienie uint16 nie szkodzi.
    size_t tx_base = 0;   // najstarsza niepotwierdzona ramka
    size_t tx_next = 0;   // pierwsza ramka jeszcze niewczytana z pliku
    size_t rx_base = 0;   // najstarsza ramka, na ktora czeka odbiornik
    bool eof_reached = false;

    while (1) {
        // 1. Dopelnij okno nadajnika nowymi danymi z pliku
        while (!eof_reached && tx_next - tx_base < win) {
            size_t s = tx_next % win;
            size_t bytes = fread(tx_buf + s * payload_size, 1, payload_size, in_file);
            if (bytes == 0) {
                eof_reached = true;
                break;
            }
            tx_len[s] = (uint16_t)bytes;
            acked[s] = false;
            tx_next++;
        }
        if (tx_base == tx_next) break;   // wszystko wyslane i potwierdzone

        // 2. Wyslij (lub ponow) kazda niepotwierdzona ramke z okna
        for (size_t n = tx_base; n < tx_next; n++) {
            size_t s = n % win;
            if (acked[s]) continue;

            uint16_t cur_seq = (uint16_t)n;
            size_t fsize = get_frame_total_size(tx_len[s], crc_type);
            FrameDynamic *tx = create_frame(FRAME_TYPE_DATA, cur_seq,
                                            tx_buf + s * payload_size, tx_len[s], crc_type);
            if (!tx) {
                printf("Blad alokacji ramki nr %u\n", cur_seq);
                goto cleanup;
            }

            stats.frames_sent++;
            if (ch_cfg.is_bsc) bsc(tx, fsize, ch_cfg.ber);
            else ge_transmit_bit(&ch, tx, fsize);

            // ---------------- ODBIORNIK ----------------
            FrameDynamic *resp = NULL;

            if (!verify_frame(tx, crc_type, fsize)) {
                stats.corrupted_data_frames++;
                printf("  [ODBIORNIK SR] Blad CRC! Odsylam NACK (czekam na seq=%u)\n",
                       (uint16_t)rx_base);
                resp = create_frame(FRAME_TYPE_NACK, (uint16_t)rx_base, NULL, 0, crc_type);
            } else if (tx->type == FRAME_TYPE_DATA && tx->len <= payload_size) {
                // odleglosc od poczatku okna odbiornika, modulo 65536
                uint16_t offset = (uint16_t)(tx->seq_number - (uint16_t)rx_base);
                uint16_t behind = (uint16_t)((uint16_t)rx_base - tx->seq_number);

                if (offset < win) {
                    size_t r = (rx_base + offset) % win;
                    if (!rx_got[r]) {
                        memcpy(rx_buf + r * payload_size, tx->data, tx->len);
                        rx_len[r] = tx->len;
                        rx_got[r] = true;
                    }
                    printf("  [ODBIORNIK SR] Odebrano seq=%u (%u B). Odsylam ACK.\n",
                           tx->seq_number, tx->len);
                    resp = create_frame(FRAME_TYPE_ACK, tx->seq_number, NULL, 0, crc_type);

                    // Oddaj do pliku ciagly fragment od poczatku okna
                    while (rx_got[rx_base % win]) {
                        size_t h = rx_base % win;
                        if (out_file) fwrite(rx_buf + h * payload_size, 1, rx_len[h], out_file);
                        rx_got[h] = false;
                        rx_base++;
                    }
                } else if (behind >= 1 && behind <= win) {
                    // Duplikat (poprzedni ACK zaginal) - tylko ponawiamy ACK
                    printf("  [ODBIORNIK SR] Duplikat seq=%u. Ponawiam ACK.\n", tx->seq_number);
                    resp = create_frame(FRAME_TYPE_ACK, tx->seq_number, NULL, 0, crc_type);
                }
            }
            free(tx);

            // ---------------- NADAJNIK ----------------
            if (resp) {
                bool sent_ack = (resp->type == FRAME_TYPE_ACK);
                if (ch_cfg.is_bsc) bsc(resp, resp_size, ch_cfg.ber);
                else ge_transmit_bit(&ch, resp, resp_size);

                bool resp_ok = verify_frame(resp, crc_type, resp_size);
                if (!resp_ok && sent_ack) stats.corrupted_ack_frames++;
                if (resp_ok && resp->type == FRAME_TYPE_ACK && resp->seq_number == cur_seq) {
                    acked[s] = true;
                }
                free(resp);
            }

            if (!acked[s]) {
                stats.retransmissions++;
                printf("  [NADAJNIK SR] Brak poprawnego ACK dla seq=%u -> retransmisja\n", cur_seq);
            }
        }

        // 3. Przesun okno nadajnika o potwierdzone ramki z poczatku
        while (tx_base < tx_next && acked[tx_base % win]) tx_base++;

        // 4. Zabezpieczenie symulacji: jesli przeklamana odpowiedz przeszla CRC jako ACK,
        // nadajnik nigdy nie ponowi tej ramki. Zamiast zawiesic sie, odbiornik zapisuje
        // w jej miejsce zera - compare_files_by_frames policzy ja jako bledna.
        while (rx_base < tx_base) {
            size_t r = rx_base % win;
            if (!rx_got[r]) {
                memset(rx_buf + r * payload_size, 0, tx_len[r]);
                rx_len[r] = tx_len[r];
            }
            if (out_file) fwrite(rx_buf + r * payload_size, 1, rx_len[r], out_file);
            rx_got[r] = false;
            rx_base++;
        }
    }

cleanup:
    free(tx_buf);
    free(tx_len);
    free(acked);
    free(rx_buf);
    free(rx_len);
    free(rx_got);
    return stats;
}

 ArqStats Go_Back_N(FILE *in_file, FILE *out_file, size_t payload_size, uint8_t crc_type, ChannelConfig ch_cfg) {
    ArqStats stats = {0, 0, 0, 0};
    size_t window_size = ch_cfg.windowsize;
    if (window_size == 0) window_size = 1;
    if (window_size > 32767) window_size = 32767;
    // Bufor cykliczny okna nadajnika (przechowuje surowe dane na wypadek retransmisji)
    uint8_t **win_buf = malloc(window_size * sizeof(uint8_t *));
    uint16_t *win_len = malloc(window_size * sizeof(uint16_t));
    bool alloc_ok = win_buf && win_len;
    for (size_t i = 0; win_buf && i < window_size; i++) {
        win_buf[i] = malloc(payload_size);
        if (!win_buf[i]) alloc_ok = false;
    }
    if (!alloc_ok) {
        printf("Blad alokacji buforow w Go_Back_N\n");
        for (size_t i = 0; win_buf && i < window_size; i++) free(win_buf[i]);
        free(win_buf);
        free(win_len);
        return stats;
    }

    GilbertElliottChannel ch = ge_init(ch_cfg);

    // Liczniki pelne (size_t); w ramce leci tylko 16 mlodszych bitow
    size_t base = 0;              // Najstarsza niepotwierdzona ramka w oknie
    size_t next_seq = 0;          // Kolejny numer sekwencyjny do wysłania
    size_t highest_read = 0;      // Ile ramek wczytano już z pliku do bufora
    uint16_t rx_expected_seq = 0; // Czego oczekuje odbiornik
    bool eof_reached = false;

    // Timer dla najstarszej ramki (base) liczony w taktach pętli
    size_t timer = 0;
    const size_t TIMEOUT_TICKS = window_size + 2;

    while (!eof_reached || base < highest_read) {
        // 1. Jeśli okno nie jest pełne, wczytaj z pliku (jeśli potrzeba) i wyślij JEDNĄ ramkę
        if ((next_seq - base) < window_size) {
            // Jeśli next_seq to nowa ramka (nie retransmisja), doczytaj ją z pliku do bufora okna
            if (next_seq == highest_read && !eof_reached) {
                size_t slot = next_seq % window_size;
                size_t bytes = fread(win_buf[slot], 1, payload_size, in_file);
                if (bytes == 0) {
                    eof_reached = true;
                } else {
                    win_len[slot] = (uint16_t)bytes;
                    highest_read++;
                }
            }

            // Wyślij ramkę next_seq, o ile jest gotowa w buforze
            if (next_seq < highest_read) {
                size_t slot = next_seq % window_size;
                size_t frame_size = get_frame_total_size(win_len[slot], crc_type);
                FrameDynamic *tx_frame = create_frame(FRAME_TYPE_DATA, (uint16_t)next_seq, win_buf[slot], win_len[slot], crc_type);

                stats.frames_sent++;

                if (ch_cfg.is_bsc) {
                    bsc(tx_frame, frame_size, ch_cfg.ber);
                } else {
                    ge_transmit_bit(&ch, tx_frame, frame_size);
                }

                // Odbiornik przetwarza ramkę i generuje odpowiedź
                FrameDynamic *response = receiver_process(tx_frame, frame_size, &rx_expected_seq, out_file, crc_type);
                free(tx_frame);

                if (response != NULL) {
                    if (response->type == FRAME_TYPE_NACK) {
                        stats.corrupted_data_frames++;
                    }

                    size_t resp_size = get_frame_total_size(0, crc_type);
                    if (ch_cfg.is_bsc) {
                        bsc(response, resp_size, ch_cfg.ber);
                    } else {
                        ge_transmit_bit(&ch, response, resp_size);
                    }

                    // Odbiór potwierdzenia: przesuwamy okno (base) i resetujemy timer
                    bool resp_ok = verify_frame(response, crc_type, resp_size);
                    // o ile ramek za base jest potwierdzana ramka (modulo 65536)
                    uint16_t ahead = (uint16_t)(response->seq_number - (uint16_t)base);
                    if (resp_ok && response->type == FRAME_TYPE_ACK && ahead <= next_seq - base) {
                        base += (size_t)ahead + 1;
                        timer = 0; // Nowa ramka na początku okna -> zerujemy timer

                        // Falszywy ACK: nadajnik przeskoczyl ramke, ktorej odbiornik nie ma.
                        // Zapisujemy zera, zeby nie zawiesic symulacji.
                        uint16_t gap = (uint16_t)((uint16_t)base - rx_expected_seq);
                        while (gap >= 1 && gap <= 32767) {
                            size_t s = (base - gap) % window_size;
                            memset(win_buf[s], 0, win_len[s]);
                            if (out_file) fwrite(win_buf[s], 1, win_len[s], out_file);
                            rx_expected_seq++;
                            gap--;
                        }
                    } else if (!resp_ok) {
                        stats.corrupted_ack_frames++;
                    }

                    free(response);
                }

                // Start timera, jeśli wysłaliśmy pierwszą niepotwierdzoną ramkę
                if (base == next_seq) {
                    timer = 0;
                }
                next_seq++;
            }
        }

        // 2. Zwiększ licznik czasu dla najstarszej niepotwierdzonej ramki (base)
        if (base < next_seq) {
            timer++;
            // TIMEOUT -> GO-BACK-N! Cofamy next_seq do base i zaczynamy słać od nowa
            if (timer >= TIMEOUT_TICKS) {
                stats.retransmissions += (next_seq - base);
                next_seq = base;
                timer = 0;
            }
        }
    }

    for (size_t i = 0; i < window_size; i++) free(win_buf[i]);
    free(win_buf);
    free(win_len);
    return stats;
}

TransmissionStats compare_files_by_frames(FILE *in_file, FILE *out_file, size_t payload_size) {
    TransmissionStats stats = {0, 0, 0,0};

    if (in_file == NULL || out_file == NULL || payload_size == 0) {
        return stats;
    }

    // Ustawiamy wskaźniki na początek plików na wypadek, gdyby były wcześniej używane
    rewind(in_file);
    rewind(out_file);

    uint8_t *buf_in = (uint8_t *)malloc(payload_size);
    uint8_t *buf_out = (uint8_t *)malloc(payload_size);
    if (buf_in == NULL || buf_out == NULL) {
        free(buf_in);
        free(buf_out);
        return stats;
    }

    while (1) {
        size_t read_in = fread(buf_in, 1, payload_size, in_file);
        size_t read_out = fread(buf_out, 1, payload_size, out_file);

        if (read_in == 0 && read_out == 0) {
            break;
        }

        stats.frames_sent++;
        bool frame_corrupted = false;

        if (read_in != read_out) {
            frame_corrupted = true;
        } else {
            for (size_t i = 0; i < read_in; i++) {
                uint8_t diff = buf_in[i] ^ buf_out[i];
                if (diff != 0) {
                    for (int bit = 0; bit < 8; bit++) {
                        if (diff & (1 << bit)) {
                            frame_corrupted = true;
                            break;
                        }
                    }
                }
                if (frame_corrupted) {
                    break;
                }
            }
        }

        if (frame_corrupted) {
            stats.frames_corrupted++;
        } else {
            stats.frames_valid++;
        }
    }

    free(buf_in);
    free(buf_out);
    return stats;
}