#include "values.h"
#include "extension.h"
#include "io.h"

#include <basehandle.h>
#include <dt_send.h>
#include <string_t.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void ReadProp(const PropDesc &d, void *entity, int objectId, uint8_t *out)
{
	const uint8_t *src = (const uint8_t *)entity + d.offset;

	switch (d.readMode)
	{
	case ReadMode_ProxyString:
	{
		memset(out, 0, d.size);
		const SendProp *prop = d.sendProp;
		if (prop && prop->GetProxyFn())
		{
			DVariant var;
			prop->GetProxyFn()(prop, entity, src, &var, 0, objectId);
			if (var.m_pString)
				strncpy((char *)out, var.m_pString, d.size - 1);
		}
		return;
	}
	case ReadMode_StringT:
	{
		memset(out, 0, d.size);
		const char *str = STRING(*(const string_t *)src);
		if (str)
			strncpy((char *)out, str, d.size - 1);
		return;
	}
	case ReadMode_Connections:
		ReadConnections(src, out);
		return;
	default:
		memcpy(out, src, d.size);
		return;
	}
}

// Shortest %g representation that round-trips back to the same float.
static void FmtFloat(float f, char *out, size_t len)
{
	if (isnan(f)) { snprintf(out, len, "nan"); return; }
	if (isinf(f)) { snprintf(out, len, f < 0 ? "-inf" : "inf"); return; }
	for (int p = 1; p <= 9; p++)
	{
		snprintf(out, len, "%.*g", p, (double)f);
		if (strtof(out, nullptr) == f)
			return;
	}
}

static size_t AppendFloats(const uint8_t *data, int count, char *out, size_t len)
{
	size_t used = 0;
	out[0] = '\0';
	for (int i = 0; i < count && used + 2 < len; i++)
	{
		float f;
		memcpy(&f, data + i * 4, 4);
		char tmp[32];
		FmtFloat(f, tmp, sizeof(tmp));
		used += snprintf(out + used, len - used, "%s%s", i ? " " : "", tmp);
	}
	return used;
}

void FormatValue(const PropDesc &d, const uint8_t *data, char *out, size_t len)
{
	switch (d.type)
	{
	case TEDType_Int:
	{
		switch (d.size)
		{
		case 1: snprintf(out, len, d.isUnsigned ? "%u" : "%d", d.isUnsigned ? (unsigned)*(const uint8_t *)data : (int)*(const int8_t *)data); break;
		case 2: { int16_t v; memcpy(&v, data, 2); snprintf(out, len, d.isUnsigned ? "%u" : "%d", d.isUnsigned ? (unsigned)(uint16_t)v : (int)v); break; }
		case 8: { int64_t v; memcpy(&v, data, 8); snprintf(out, len, d.isUnsigned ? "%llu" : "%lld", d.isUnsigned ? (unsigned long long)v : (long long)v); break; }
		default: { int32_t v; memcpy(&v, data, 4); snprintf(out, len, d.isUnsigned ? "%u" : "%d", d.isUnsigned ? (unsigned)v : (int)v); break; }
		}
		return;
	}
	case TEDType_Bool:
	{
		bool any = false;
		for (int i = 0; i < d.size; i++) any |= data[i] != 0;
		snprintf(out, len, any ? "1" : "0");
		return;
	}
	case TEDType_Float:      AppendFloats(data, 1, out, len); return;
	case TEDType_Vector2D:   AppendFloats(data, 2, out, len); return;
	case TEDType_Vector:     AppendFloats(data, 3, out, len); return;
	case TEDType_Quaternion: AppendFloats(data, 4, out, len); return;
	case TEDType_Color:
		snprintf(out, len, "%d %d %d %d", data[0], data[1], data[2], data[3]);
		return;
	case TEDType_EHandle:
	{
		uint32_t raw;
		memcpy(&raw, data, 4);
		CBaseHandle h((unsigned long)raw);
		if (!h.IsValid())
			snprintf(out, len, "-1");
		else
			snprintf(out, len, "#%d", h.GetEntryIndex());
		return;
	}
	case TEDType_Connections:
		FormatConnections(data, out, len);
		return;
	case TEDType_Pointer:
	{
		uintptr_t v = 0;
		memcpy(&v, data, d.size < (int)sizeof(v) ? d.size : (int)sizeof(v));
		snprintf(out, len, "0x%llx", (unsigned long long)v);
		return;
	}
	case TEDType_String:
	{
		size_t n = strnlen((const char *)data, d.size);
		if (n >= len) n = len - 1;
		memcpy(out, data, n);
		out[n] = '\0';
		return;
	}
	default:
	{
		size_t used = 0;
		out[0] = '\0';
		for (int i = 0; i < d.size && i < 32 && used + 3 < len; i++)
			used += snprintf(out + used, len - used, "%02x", data[i]);
		return;
	}
	}
}

static bool Fail(char *error, size_t errlen, const char *msg)
{
	if (error && errlen)
		snprintf(error, errlen, "%s", msg);
	return false;
}

static int ParseFloats(const char *text, float *f, int count)
{
	const char *p = text;
	int n = 0;
	while (n < count)
	{
		char *end;
		f[n] = strtof(p, &end);
		if (end == p)
			break;
		p = end;
		n++;
	}
	return n;
}

bool ParseValue(const PropDesc &d, const char *text, uint8_t *out, char *error, size_t errlen)
{
	switch (d.type)
	{
	case TEDType_Int:
	{
		char *end;
		long long v = strtoll(text, &end, 0);
		if (end == text)
			return Fail(error, errlen, "expected an integer");
		memcpy(out, &v, d.size <= 8 ? d.size : 8);   // little endian
		return true;
	}
	case TEDType_Bool:
	{
		bool v = atoi(text) != 0 || !strcmp(text, "true");
		memset(out, 0, d.size);
		out[0] = v ? 1 : 0;
		return true;
	}
	case TEDType_Float:
	case TEDType_Vector2D:
	case TEDType_Vector:
	case TEDType_Quaternion:
	{
		int want = d.type == TEDType_Float ? 1 : d.type == TEDType_Vector2D ? 2 : d.type == TEDType_Vector ? 3 : 4;
		float f[4] = {0, 0, 0, 0};
		if (ParseFloats(text, f, want) != want)
			return Fail(error, errlen, "wrong number of float components");
		memcpy(out, f, want * 4);
		return true;
	}
	case TEDType_Color:
	{
		int c[4] = {0, 0, 0, 255};
		int n = sscanf(text, "%d %d %d %d", &c[0], &c[1], &c[2], &c[3]);
		if (n < 3)
			return Fail(error, errlen, "expected 'r g b [a]'");
		for (int i = 0; i < 4; i++) out[i] = (uint8_t)c[i];
		return true;
	}
	default:
		return Fail(error, errlen, "writing this type is not supported");
	}
}
