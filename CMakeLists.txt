cmake_minimum_required(VERSION 4.3)
project(Arq_sim C)

set(CMAKE_C_STANDARD 11)

add_executable(Arq_sim main.c
        Eliott-Gilbert.c
        BSC.c
        FileLoader.c
        CRC.c
        Hamming.c
        ARQ.c
        DetectionDecoder.c
        Channel.c
        ARQ.h
        CRC.h
        FileLoader.h
        BSC.h
        DetectionDecoder.h
        Eliott-Gilbert.h
)
