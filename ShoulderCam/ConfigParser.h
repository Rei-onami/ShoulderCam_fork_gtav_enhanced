#pragma once
class ConfigParser {
  public:
    static void WriteText( const std::string & section, const std::string & key, std::string & text );
    static int32_t GetInt( const std::string & section, const std::string & key, int32_t defaultValue = 0 );
    static float GetFloat( const std::string & section, const std::string & key, float defaultValue = 0 );
    static std::string GetText( const std::string & section, const std::string & key, const std::string & defaultValue = "" );
};
