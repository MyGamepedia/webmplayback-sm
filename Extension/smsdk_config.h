#ifndef _INCLUDE_WEBMPLAYER_CONFIG_H_
#define _INCLUDE_WEBMPLAYER_CONFIG_H_

#define SMEXT_CONF_NAME          "WebM Player"
#define SMEXT_CONF_DESCRIPTION   "WebM playback for Black Mesa clients"
#define SMEXT_CONF_VERSION       "0.4.1"
#define SMEXT_CONF_AUTHOR        "danii / OpenAI"
#define SMEXT_CONF_URL           ""
#define SMEXT_CONF_LOGTAG        "WEBMPLAYER"
#define SMEXT_CONF_LICENSE       "GPL"
#define SMEXT_CONF_DATESTRING    __DATE__

#define SMEXT_LINK(name) SDKExtension *g_pExtensionIface = name;

#define SMEXT_CONF_METAMOD
#define SMEXT_ENABLE_FORWARDSYS

#endif
