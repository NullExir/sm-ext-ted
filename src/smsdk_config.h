#ifndef _INCLUDE_TENTDEV_SMSDK_CONFIG_H_
#define _INCLUDE_TENTDEV_SMSDK_CONFIG_H_

#define SMEXT_CONF_NAME         "tEntDev"
#define SMEXT_CONF_DESCRIPTION  "Entity introspection and tick-sliced change watching (netprops, datamaps, netclasses)"
#define SMEXT_CONF_VERSION      "2.0.0"
#define SMEXT_CONF_AUTHOR       "Thrawn"
#define SMEXT_CONF_URL          "http://www.sourcemod.net/"
#define SMEXT_CONF_LOGTAG       "TED"
#define SMEXT_CONF_LICENSE      "GPL"
#define SMEXT_CONF_DATESTRING   __DATE__

#define SMEXT_LINK(name) SDKExtension *g_pExtensionIface = name;

#define SMEXT_CONF_METAMOD

#define SMEXT_ENABLE_FORWARDSYS
#define SMEXT_ENABLE_GAMEHELPERS

#endif // _INCLUDE_TENTDEV_SMSDK_CONFIG_H_
