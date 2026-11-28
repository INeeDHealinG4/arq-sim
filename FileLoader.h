#ifndef FILE_PROCESSOR_H
#define FILE_PROCESSOR_H

#include <stddef.h>
#include <stdint.h>
#include "ARQ.h"
#include "Eliott-Gilbert.h"

void LoadingAndWriting(size_t target_frame_size, const char *filename, uint8_t crc_type, ChannelConfig ch_cfg);

#endif