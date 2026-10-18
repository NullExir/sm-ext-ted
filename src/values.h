#ifndef _INCLUDE_TED_VALUES_H_
#define _INCLUDE_TED_VALUES_H_

#include "ted_types.h"
#include <stddef.h>

// Copies the current raw/shadow bytes of `d` out of `entity` into `out` (d.size bytes).
void ReadProp(const PropDesc &d, void *entity, int objectId, uint8_t *out);

// Formats bytes produced by ReadProp as human readable text.
void FormatValue(const PropDesc &d, const uint8_t *data, char *out, size_t len);

// Parses `text` into `out` (d.size bytes) so it can be written back to the entity.
// Returns false and fills `error` when the type is unsupported or the text is malformed.
bool ParseValue(const PropDesc &d, const char *text, uint8_t *out, char *error, size_t errlen);

#endif
