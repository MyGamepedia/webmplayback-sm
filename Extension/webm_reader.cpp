//========= WebM Player for Black Mesa ========================================//
//
// Purpose: Share the loose-file libwebm reader between playback and codec tests.
//
//=============================================================================//

#include "webm_reader.h"

#if !defined( _WIN32 )
#define _fseeki64 fseeko64
#define _ftelli64 ftello64
#endif

//-----------------------------------------------------------------------------
// Purpose: Open a loose WebM file for binary reads.
//-----------------------------------------------------------------------------
WebmMkvReader::WebmMkvReader( const char *pszPath ) : m_pFile( std::fopen( pszPath, "rb" ) )
{
}

//-----------------------------------------------------------------------------
// Purpose: Close the file after the segment has been released.
//-----------------------------------------------------------------------------
WebmMkvReader::~WebmMkvReader()
{
	if ( m_pFile )
		std::fclose( m_pFile );
}

//-----------------------------------------------------------------------------
// Purpose: Report whether the reader acquired a file handle.
//-----------------------------------------------------------------------------
bool WebmMkvReader::IsOpen() const
{
	return m_pFile != nullptr;
}

//-----------------------------------------------------------------------------
// Purpose: Satisfy an absolute byte request or report a short read to libwebm.
//-----------------------------------------------------------------------------
int WebmMkvReader::Read( long long position, long length, unsigned char *pBuffer )
{
	if ( !m_pFile || position < 0 || length < 0 || !pBuffer )
		return -1;
	if ( _fseeki64( m_pFile, position, SEEK_SET ) != 0 )
		return -1;
	return std::fread( pBuffer, 1, static_cast<size_t>( length ), m_pFile ) == static_cast<size_t>( length ) ? 0 : -1;
}

//-----------------------------------------------------------------------------
// Purpose: Measure the complete file while preserving the read position.
//-----------------------------------------------------------------------------
int WebmMkvReader::Length( long long *pTotal, long long *pAvailable )
{
	if ( !m_pFile )
		return -1;

	// Length queries must not disturb the parser cursor.
	const long long oldPosition = _ftelli64( m_pFile );
	if ( oldPosition < 0 || _fseeki64( m_pFile, 0, SEEK_END ) != 0 )
		return -1;
	const long long length = _ftelli64( m_pFile );
	if ( length < 0 || _fseeki64( m_pFile, oldPosition, SEEK_SET ) != 0 )
		return -1;
	if ( pTotal )
		*pTotal = length;
	if ( pAvailable )
		*pAvailable = length;
	return 0;
}
