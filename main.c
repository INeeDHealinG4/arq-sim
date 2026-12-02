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
    size_t target_frame_size = 32; //Rozmiar paczki danych w bajtach
    const char *input_file = "test.bin"; //Nazwa pliku wejściowego
    uint8_t crc_type = 16; //Wybór typu CRC
    double ber = 0.0001; //szans na błąd w kanale BSC
    bool isbsc=false; //jesli bsc jest false, to korzystamy z gilberta-eliotta
    double p= 0.001;
    double r=0.05;
    double k=1e-4;
    double h=0.7;
    size_t windowsize=4;
    ChannelConfig ch_cfg=create_channel_config(isbsc, ber,p,r,k,h, windowsize);

    LoadingAndWriting(target_frame_size, input_file, crc_type, ch_cfg);


    return 0;
}

// $bytes = New-Object byte[] (500 * 1024); (New-Object Random).NextBytes($bytes); [IO.File]::WriteAllBytes("dane.bin", $bytes)

//ta komenda w terminalu generuje nowy plik o nazwie dane.bin (zeby zadzialalo, to trzeba wrzucic do folderu "cmake-build-debug")
