/* Copyright (c) 2025 ThePedroo. All rights reserved.
 *
 * This source code is licensed under the GNU AGPLv3 License found in the
 * LICENSE file in the root directory of this source tree.
 */

#include <stdlib.h>
#include <stdint.h>
#include <limits.h>

#include "logging.h"

#include "sleb128.h"

void sleb128_decoder_init(sleb128_decoder *decoder, const uint8_t *buffer, size_t count) {
  decoder->current = buffer;
  decoder->end = buffer + count;
}

bool sleb128_decode(sleb128_decoder *decoder, int64_t *out) {
  if (!decoder || !out) return false;

  uint64_t value = 0;
  size_t shift = 0;
  uint8_t byte = 0;
  const size_t size = sizeof(int64_t) * CHAR_BIT;

  do {
    if (decoder->current >= decoder->end || shift >= size) {
      LOGE("Failed to decode SLEB128: buffer overrun or overflow");
      return false;
    }

    byte = *decoder->current++;
    value |= ((uint64_t)(byte & 0x7F)) << shift;
    shift += 7;
  } while (byte & 0x80);

  if (shift < size && (byte & 0x40)) {
    value |= (~(uint64_t)0) << shift;
  }

  *out = (int64_t)value;
  return true;
}