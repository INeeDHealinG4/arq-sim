#ifndef ARQ_SIM_ARQ_H
#define ARQ_SIM_ARQ_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "Eliott-Gilbert.h"

#define FRAME_PREAMBLE 0x7E

typedef enum {
    FRAME_TYPE_DATA = 0x01,
    FRAME_TYPE_ACK  = 0x02,
    FRAME_TYPE_NACK = 0x03
} FrameType;

typedef enum {
    CRC_TYPE_8  = 8,
    CRC_TYPE_16 = 16,
    CRC_TYPE_32 = 32
} CrcType;

typedef struct {
    size_t frames_sent;
    size_t frames_valid;
    size_t frames_corrupted;
    size_t undetected_corrupted_frames;
} TransmissionStats;

static inline size_t get_crc_size(uint8_t crc_type) {
    switch (crc_type) {
        case CRC_TYPE_8:  return 1;
        case CRC_TYPE_16: return 2;
        case CRC_TYPE_32:
        default:          return 4;
    }
}

#pragma pack(push, 1)

typedef struct {
    uint8_t  preamble;   // 1 B
    uint8_t  type;       // 1 B (np. typ ramki + info o CRC)
    uint16_t len;        // 2 B - długość samego payloadu
    uint16_t seq_number; // 2 B
    uint8_t  data[];     // najpierw payload (len bajtów), potem CRC (1, 2 lub 4 B)
} FrameDynamic;
#pragma pack(pop)

static inline size_t get_frame_total_size(uint16_t payload_len, uint8_t crc_type) {
    return sizeof(FrameDynamic) + payload_len + get_crc_size(crc_type);
}
typedef struct {
    size_t frames_sent;
    size_t retransmissions;
    size_t corrupted_data_frames;
    size_t corrupted_ack_frames;
} ArqStats;

// Tworzy ramkę w pamięci, kopiuje dane i oblicza CRC z całej ramki
FrameDynamic* create_frame(uint8_t type, uint16_t seq_number, const uint8_t *data, uint16_t len, uint8_t crc_type);
TransmissionStats compare_files_by_frames(FILE *in_file, FILE *out_file, size_t payload_size);
// Pomocnicza funkcja zwracająca całkowity rozmiar ramki w bajtach

ArqStats Stop_And_Wait(FILE *in_file, FILE *out_file, size_t payload_size, uint8_t crc_type, ChannelConfig ch_cfg);
ArqStats Go_Back_N(FILE *in_file, FILE *out_file, size_t payload_size, uint8_t crc_type,ChannelConfig ch_cfg);

ArqStats Selective_Repeat(FILE *in_file, FILE *out_file, size_t payload_size, size_t window_size, uint8_t crc_type, ChannelConfig ch_cfg);

#endif // ARQ_SIM_ARQ_H