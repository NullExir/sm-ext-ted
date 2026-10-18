#ifndef _INCLUDE_TED_TYPES_H_
#define _INCLUDE_TED_TYPES_H_

#include <stdint.h>
#include <string>
#include <vector>

class SendProp;

// Bit values: usable as a mask.
enum TEDDomain
{
	TEDDomain_Net  = 1,   // SendProp   (Prop_Send)
	TEDDomain_Data = 2,   // datamap    (Prop_Data)
	TEDDomain_Conn = 4,   // output connection lists: one pseudo property per entity output
};

// Keep in sync with tentdev.inc
enum TEDType
{
	TEDType_Int = 0,
	TEDType_Float,
	TEDType_Vector,
	TEDType_Vector2D,
	TEDType_Quaternion,
	TEDType_String,
	TEDType_Bool,
	TEDType_Color,
	TEDType_EHandle,
	TEDType_Pointer,
	TEDType_Raw,
	TEDType_Connections,   // count + hash of an output's connection list (see io.h)
};

enum ReadMode
{
	ReadMode_Memcpy = 0,   // copy `size` raw bytes from entity memory
	ReadMode_ProxyString,  // net DPT_String: call the SendProp proxy, store the string
	ReadMode_StringT,      // datamap string_t / model / sound name: deref, store the string
	ReadMode_Connections,  // output: walk the CEventAction list, store a ConnState summary
};

static const int kStringShadowSize = 256;

struct PropDesc
{
	TEDDomain   domain = TEDDomain_Net;
	TEDType     type = TEDType_Raw;
	ReadMode    readMode = ReadMode_Memcpy;
	bool        isUnsigned = false;

	std::string name;        // leaf name, array elements as "name[3]"
	std::string path;        // dotted path through nested tables/embedded maps, includes leaf
	std::string declaredIn;  // net: SendTable name, data: datamap class name
	std::string keyName;     // data: mapper keyvalue name (FTYPEDESC_KEY), else empty. conn: C++ member name

	int         offset = 0;  // from entity base
	int         size = 0;    // bytes held in a shadow copy
	int         bits = 0;    // net only: wire bits
	int         flags = 0;   // net: SPROP_*, data: FTYPEDESC_*
	const SendProp *sendProp = nullptr;
};

struct ClassDesc
{
	std::string           name;     // netclass name, or datamap class name
	TEDDomain             domain = TEDDomain_Net;
	std::vector<PropDesc> props;
};

#endif
