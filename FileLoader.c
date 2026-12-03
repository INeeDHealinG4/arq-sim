#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include "ARQ.h"
#include "Eliott-Gilbert.h"

void LoadingAndWriting(size_t target_frame_size, const char *filename, uint8_t crc_type, ChannelConfig ch_cfg){

    size_t crc_bytes = (crc_type == CRC_TYPE_8) ? 1 : (crc_type == CRC_TYPE_16) ? 2 : 4;
    size_t overhead = sizeof(FrameDynamic) + crc_bytes;

    if (target_frame_size <= overhead) {
        printf("Blad: Docelowy rozmiar ramki (%zu B) jest za maly dla wybranego CRC!\n", target_frame_size);
        return;
    }

    size_t payload_size = target_frame_size - overhead;

    FILE *ReadAnyToBinary = fopen(filename, "rb");
    if (ReadAnyToBinary == NULL) {
        perror("Blad otwarcia pliku wejściowego");
        return;
    }

    fseek(ReadAnyToBinary, 0, SEEK_END);
    long file_size = ftell(ReadAnyToBinary);
    rewind(ReadAnyToBinary);

    size_t frames = (file_size + payload_size - 1) / payload_size;
    printf("Rozmiar pliku: %ld bajtow\n", file_size);
    printf("Przewidywana liczba ramek: %zu\n\n", frames);

    FILE *WriteToBinary = fopen("wyjscie.bin", "wb+");
    if (WriteToBinary == NULL) {
        perror("Blad tworzenia pliku wyjsciowego");
        fclose(ReadAnyToBinary);
        return;
    }


    //ArqStats stats = Stop_And_Wait(ReadAnyToBinary, WriteToBinary, payload_size, crc_type, ch_cfg);
    //ArqStats stats = Go_Back_N(ReadAnyToBinary, WriteToBinary, payload_size, crc_type, ch_cfg);

    //Wywołanie Selective Repeat
    ArqStats stats = Selective_Repeat(ReadAnyToBinary, WriteToBinary, payload_size, ch_cfg.windowsize, crc_type, ch_cfg);

    // Porównanie plików bit po bicie z podziałem na ramki o długości payload_size
    TransmissionStats file_stats = compare_files_by_frames(ReadAnyToBinary, WriteToBinary, payload_size);

    printf("\nPODSUMOWANIE TRANSMISJI\n");
    printf("Wyslane ramki danych:       %zu\n", stats.frames_sent);
    printf("Retransmisje:               %zu\n", stats.retransmissions);
    printf("Uszkodzone ramki DATA:      %zu\n", stats.corrupted_data_frames);
    printf("Uszkodzone ramki ACK:       %zu\n", stats.corrupted_ack_frames);

    printf("\nWERYFIKACJA PLIKU WYJSCIOWEGO\n");
    printf("Porownane ramki (payload):  %zu\n", file_stats.frames_sent);
    printf("Poprawne ramki:             %zu\n", file_stats.frames_valid);
    printf("Bledne ramki (niewykryte):  %zu\n", file_stats.frames_corrupted);

    fclose(ReadAnyToBinary);
    fclose(WriteToBinary);
}