//========= WebM Player for Black Mesa ========================================//
//
// Purpose: Share the loose-file libwebm reader between playback and codec tests.
//
//=============================================================================//

#ifndef WEBM_READER_H
#define WEBM_READER_H

#include <mkvparser/mkvparser.h>
#include <cstdio>

class WebmMkvReader final : public mkvparser::IMkvReader
{
public:
	explicit WebmMkvReader( const char *pszPath );
	~WebmMkvReader() override;

	bool IsOpen() const;
	int Read( long long position, long length, unsigned char *pBuffer ) override;
	int Length( long long *pTotal, long long *pAvailable ) override;

private:
	WebmMkvReader( const WebmMkvReader & ) = delete;
	WebmMkvReader &operator=( const WebmMkvReader & ) = delete;

	FILE *m_pFile = nullptr;
};

#endif
