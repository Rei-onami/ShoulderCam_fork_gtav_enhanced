#include "stdafx.h"

static char g_logBuffer[4000];

namespace Utility {
Logger::Logger() : path( GetWorkingDirectory() + GetModuleName( nullptr ) + ".log" )
{ }

void Logger::Write( const char * format, ... ) const {

    va_list va;
    va_start( va, format );
    vsprintf_s( g_logBuffer, format, va );
    va_end( va );

    std::ofstream ofs( path, std::ios::app );

    const auto str = FormatString( "[%s] [LOG] %s\n", GetShortTimeString().c_str(), g_logBuffer );

    ofs << str;

    ofs.close();

#ifdef _DEBUG
    OutputDebugStringA( str.c_str() );
#endif
}

void Logger::Remove() const {

    if ( !FileExists( path ) ) return;

    remove( path.c_str() );
}

Logger::~Logger() {

    // the log is intentionally kept on exit so it can be read after the game is closed;
    // it is truncated once at startup instead (see scriptMain)
}
}
