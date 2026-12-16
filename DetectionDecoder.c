#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "DetectionDecoder.h"
#include "CRC.h"

bool verify_frame(const FrameDynamic *frame, uint8_t crc_type, size_t total_size) {
    size_t crc_size = get_crc_size(crc_type);
    if (frame == NULL || total_size < sizeof(FrameDynamic) + crc_size) {
        return false;
    }

    size_t header_and_payload_size = sizeof(FrameDynamic) + frame->len;
    if (header_and_payload_size + crc_size != total_size) {
        return false;
    }

    const uint8_t *crc_ptr = frame->data + frame->len;

    switch (crc_type) {
        case CRC_TYPE_8: {
            uint8_t received_crc = 0;
            memcpy(&received_crc, crc_ptr, sizeof(received_crc));
            return calculate_crc8((const uint8_t *)frame, header_and_payload_size) == received_crc;
        }
        case CRC_TYPE_16: {
            uint16_t received_crc = 0;
            memcpy(&received_crc, crc_ptr, sizeof(received_crc));
            return calculate_crc16((const uint8_t *)frame, header_and_payload_size) == received_crc;
        }
        case CRC_TYPE_32:
        default: {
            uint32_t received_crc = 0;
            memcpy(&received_crc, crc_ptr, sizeof(received_crc));
            return calculate_crc32((const uint8_t *)frame, header_and_payload_size) == received_crc;
        }
    }
}

FrameDynamic* receiver_process(const FrameDynamic *incoming, size_t total_size, uint16_t *expected_seq, FILE *out_file, uint8_t crc_type) {
    // 1. Sprawdzenie poprawności CRC całej ramki
    if (!verify_frame(incoming, crc_type, total_size)) {
        printf("  [ODBIORNIK] Blad CRC! Odsyłam NACK dla seq=%u\n", *expected_seq);
        return create_frame(FRAME_TYPE_NACK, *expected_seq, NULL, 0, crc_type);
    }

    // 2. Oczekiwana, poprawna ramka z danymi
    if (incoming->type == FRAME_TYPE_DATA && incoming->seq_number == *expected_seq) {
        if (out_file != NULL && incoming->len > 0) {
            fwrite(incoming->data, 1, incoming->len, out_file);
        }
        printf("  [ODBIORNIK] Odebrano poprawnie seq=%u (%u B). Odsylam ACK.\n", incoming->seq_number, incoming->len);
        (*expected_seq)++;
        return create_frame(FRAME_TYPE_ACK, incoming->seq_number, NULL, 0, crc_type);
    }

    // 3. Duplikat ramki (gdy poprzedni ACK uległ przekłamaniu w kanale powrotnym)
    // Odleglosc liczona modulo 65536, zeby dzialalo tez po przekreceniu licznika
    uint16_t behind = (uint16_t)(*expected_seq - incoming->seq_number);
    if (incoming->type == FRAME_TYPE_DATA && behind >= 1 && behind <= 32767) {
        printf("  [ODBIORNIK] Duplikat seq=%u (poprzedni ACK uszkodzony). Ponawiam ACK.\n", incoming->seq_number);
        return create_frame(FRAME_TYPE_ACK, incoming->seq_number, NULL, 0, crc_type);
    }

    return NULL;
}