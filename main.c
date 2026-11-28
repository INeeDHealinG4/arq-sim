#include <stdbool.h>
#include <stdio.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include "FileLoader.h"

int main(void) {
    srand((unsigned int)time(NULL));

    printf("Start\n");

    //Parametry
    size_t target_frame_size = 16; //Rozmiar paczki danych w bajtach
    const char *input_file = "dane.bin"; //Nazwa pliku wejściowego
    uint8_t crc_type = 16; //Wybór typu CRC
    double ber = 0.0001; //szans na błąd w kanale BSC
    bool isbsc=false; //jesli bsc jest false, to korzystamy z gilberta-eliotta
    double p= 0.001;
    double r=0.05;
    double k=1e-4;
    double h=0.7;

    LoadingAndWriting(target_frame_size, input_file, crc_type, ber,isbsc);


    return 0;
}

// $bytes = New-Object byte[] (500 * 1024); (New-Object Random).NextBytes($bytes); [IO.File]::WriteAllBytes("dane.bin", $bytes)

//ta komenda w terminalu generuje nowy plik o nazwie dane.bin (zeby zadzialalo, to trzeba wrzucic do folderu "cmake-build-debug")



//     GilbertElliottChannel ch;
//     // p = 0.001, r = 0.05 (średnia paczka 20 bitów), k = 1e-5, h = 0.7 (30% błędów w stanie B)
//     ge_init(&ch, 0.001, 0.05, 1e-5, 0.7);
//
//     const size_t N = 1000000;
//     size_t errors = 0;
//
//     for (size_t i = 0; i < N; i++) {
//         uint8_t tx = 0;
//         uint8_t rx = ge_transmit_bit(&ch, tx);
//         if (rx != tx) {
//             errors++;
//         }
//     }
//
//     printf("Zmierzony BER: %.6f\n", (double)errors / (double)N);
//     return 0;
// }