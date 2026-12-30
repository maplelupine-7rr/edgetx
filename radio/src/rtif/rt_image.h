/*
 * Copyright (C) EdgeTX
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#pragma once

// RtImg::ModelData and RtImg::RadioData, the data that the UI sends to the RT.
// On the RT these are the normal structs. Included by datastructs.h only.

#if defined(RTIF_ROLE_RT)

namespace RtImg {
using ::ModelData;
using ::RadioData;
}

#else

namespace RtImg {
#define RTIF_IMAGE
#include "datastructs_private.h"
#undef RTIF_IMAGE
}

#endif

namespace RtImg {

// Byte offset of the first field with a value that the RT must not use, or -1
int rtImageValidate(const ModelData& image);
int rtImageValidate(const RadioData& image);

// CRC-32 of the image. Values that the RT changes itself count as 0.
uint32_t rtImageCrc(const ModelData& image);
uint32_t rtImageCrc(const RadioData& image);

uint32_t crc32Add(uint32_t crc, const void* data, size_t size);

#if defined(RTIF_ROLE_RT)
// Except for a value that the RT changes itself
bool isSameSensor(TelemetrySensor a, TelemetrySensor b);
#else
// The Lua outputs that a throttle channel depends on, found only from the
// settings. Bit n is output n % 6 of script n / 6.
uint64_t luaThrottleOutputs(const ::ModelData& data);

// Sets the whole image; bits that have no source are 0
void copyToRt(ModelData& image, const ::ModelData& data);
void copyToRt(RadioData& image, const ::RadioData& data);

// Sets only the fields of the image; the others keep their value
void copyFromRt(::ModelData& data, const ModelData& image);
void copyFromRt(::RadioData& data, const RadioData& image);
#endif

#if defined(RTIF_ROLE_UI)
constexpr size_t FIELD_NAME_SIZE = 32;
// Of the field at a byte offset, for example mixData[12]
void rtImageFieldName(char (&name)[FIELD_NAME_SIZE], bool isModel,
                      uint16_t offset);
#endif
}

#include "chksize.h"

// The sizes must be the same in both roles. They only change together with the
// data layout.
#define RTIMG_MODEL_SIZE 5764
#define RTIMG_RADIO_SIZE 921

static inline void check_rt_image()
{
  check_size<RtImg::ModelData, RTIMG_MODEL_SIZE>();
  check_size<RtImg::RadioData, RTIMG_RADIO_SIZE>();
#if !defined(RTIF_ROLE_RT)
  // One generated YAML file serves all boards, so the complete structs must not
  // depend on the board either
  check_size<ModelData, 7917>();
  check_size<RadioData, 1061>();
#endif
}
