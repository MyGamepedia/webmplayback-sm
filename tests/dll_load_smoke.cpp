#include <Windows.h>

#include <cstdio>

//-----------------------------------------------------------------------------
// Purpose: Check that Windows can load the extension with the game libraries.
//-----------------------------------------------------------------------------
int main( int argc, char **argv )
{
	if ( argc != 3 )
	{
		std::fprintf( stderr, "usage: dll_load_smoke <game-bin-directory> <extension.dll>\n" );
		return 2;
	}

	if ( !SetDllDirectoryA( argv[1] ) )
	{
		std::fprintf( stderr, "SetDllDirectory failed: %lu\n", static_cast<unsigned long>( GetLastError() ) );
		return 3;
	}

	HMODULE hModule = LoadLibraryA( argv[2] );
	if ( !hModule )
	{
		std::fprintf( stderr, "LoadLibrary failed: %lu\n", static_cast<unsigned long>( GetLastError() ) );
		return 4;
	}

	std::printf( "extension loaded successfully\n" );
	FreeLibrary( hModule );
	return 0;
}
