#include "stdafx.h"
#include "ConfigParser.h"
#include <sstream>

static Utility::CConfig g_configFile;

static char g_charBuffer[0x200];

void ConfigParser::WriteText( const std::string & section, const std::string & key, std::string & text ) {

    g_configFile.setText( section.c_str(), key.c_str(), text.c_str() );
}

int32_t ConfigParser::GetInt( const std::string & section, const std::string & key, const int32_t defaultValue ) {

    if ( !g_configFile.getText( g_charBuffer, section.c_str(), key.c_str() ) )
        return defaultValue;

    int32_t result = defaultValue;
    std::stringstream sstream;
    sstream << g_charBuffer;
    sstream >> result;
    return result;
}

float ConfigParser::GetFloat( const std::string & section, const std::string & key, const float defaultValue ) {

    if ( !g_configFile.getText( g_charBuffer, section.c_str(), key.c_str() ) )
        return defaultValue;

    float result = defaultValue;
    std::stringstream sstream;
    sstream << g_charBuffer;
    sstream >> result;
    return result;
}

std::string ConfigParser::GetText( const std::string & section, const std::string & key, const std::string & defaultValue ) {

    if ( !g_configFile.getText( g_charBuffer, section.c_str(), key.c_str() ) )
        return defaultValue;

    return g_charBuffer;
}
