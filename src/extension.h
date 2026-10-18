#ifndef _INCLUDE_TENTDEV_EXTENSION_H_
#define _INCLUDE_TENTDEV_EXTENSION_H_

#include "smsdk_ext.h"
#include <IForwardSys.h>

class TEntDev : public SDKExtension
{
public: // SDKExtension
	bool SDK_OnLoad(char *error, size_t maxlength, bool late) override;
	void SDK_OnUnload() override;
	bool SDK_OnMetamodLoad(ISmmAPI *ismm, char *error, size_t maxlen, bool late) override;

public: // SourceHook callbacks
	void Hook_GameFramePre(bool simulating);
	void Hook_GameFramePost(bool simulating);
	void Hook_PreClientUpdatePre(bool simulating);
	void Hook_PreClientUpdatePost(bool simulating);
	float Hook_ProcessUsercmdsPre(edict_t *player, bf_read *buf, int numcmds, int totalcmds,
	                              int dropped_packets, bool ignore, bool paused);
	float Hook_ProcessUsercmdsPost(edict_t *player, bf_read *buf, int numcmds, int totalcmds,
	                               int dropped_packets, bool ignore, bool paused);
};

extern TEntDev g_TEntDev;
extern CGlobalVars *gpGlobals;
extern IServerGameClients *g_pServerClients;

extern const sp_nativeinfo_t g_TEDNativeList[];

#endif
