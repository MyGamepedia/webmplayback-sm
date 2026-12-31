#ifndef _INCLUDE_WEBMPLAYER_EXTENSION_H_
#define _INCLUDE_WEBMPLAYER_EXTENSION_H_

#include "smsdk_ext.h"
#include "webm_material.h"

#include <filesystem.h>
#include <materialsystem/imaterialsystem.h>
#include <tier1/convar.h>

#include <string>

enum class WebmStopReason
{
	NaturalEnd,
	UserSkip,
	Replaced,
	RuntimeError,
	WindowQuit,
	ExtensionShutdown
};

class WebmPlayerExtension final : public SDKExtension, public IConCommandBaseAccessor
{
public:
	bool SDK_OnMetamodLoad( ISmmAPI *ismm, char *error, size_t nMaxLength, bool bLate ) override;
	bool SDK_OnMetamodUnload( char *error, size_t nMaxLength ) override;
	bool SDK_OnLoad( char *error, size_t nMaxLength, bool bLate ) override;
	void SDK_OnUnload() override;

	bool RegisterConCommandBase( ConCommandBase *pCommand ) override;

	bool Play( const char *pszPath, const WebmPlaybackOptions &options, std::string &error );
	bool Pause();
	bool Unpause();
	bool IsPlaying() const { return m_pPlayback != nullptr; }

	void HandlePlayCommand( const CCommand &command );
	void HookMaterialSystemSwapBuffers();

private:
	bool ResolveMaterialSystem( char *error, size_t nMaxLength );
	bool InstallMaterialSwapBuffersHook( std::string &error );
	void RemoveMaterialSwapBuffersHook();
	bool ResolvePhysicalPath(
		const char *pszPath, std::string &normalized, std::string &physical, std::string &error ) const;
	void RunBlockingPlayback();
	bool PumpBlockingWindowMessages();
	void WaitForNextFrame( unsigned int milliseconds );
	void ResetSkipKeyState();
	bool PollSkipPressed();
	void FinishCurrentPlayback( WebmStopReason reason, bool bRestoreMaterialThreading = true, bool bFireForward = true,
		bool bKeepRenderHook = false );
	void RestoreMaterialThreading();
	void FireStart( const char *pszPath );
	void FireEnd( const char *pszPath, bool bInterrupted );
	void Shutdown();

private:
	IFileSystem *m_pFileSystem = nullptr;
	IForward *m_pOnStart = nullptr;
	IForward *m_pOnEnd = nullptr;
	WebmMaterial *m_pPlayback = nullptr;
	int m_nMaterialSwapBuffersHookId = 0;
	bool m_bBlockingLoopActive = false;
	bool m_bPlayTransitionActive = false;
	bool m_bCurrentPlaybackStartForwardFired = false;
	bool m_bEscWasDown = false;
	bool m_bSpaceWasDown = false;
	bool m_bReturnWasDown = false;
	bool m_bMaterialThreadingChanged = false;
	bool m_bPreviousMaterialThreading = true;
};

extern WebmPlayerExtension g_WebmPlayer;
extern const sp_nativeinfo_t g_WebmPlayerNatives[];

#endif
