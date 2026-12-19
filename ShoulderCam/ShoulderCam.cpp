#include "stdafx.h"
#include "ConfigParser.h"
#include <cmath>

using namespace Utility;

// ShoulderCam for GTA V Enhanced (ScriptHookV).
//
// Life cycle:
//   1. the game build is checked ONCE. Any other build: the mod stays completely inert (no log, no ini, no memory access).
//   2. the ini is read ONCE, everything is kept in plain variables.
//   3. the aim camera objects are located ONCE (block size cached in the [Cache] section of the same ini).
//   4. while the player is not aiming the script only looks at the aim flag a few times per second;
//      the keyboard handler is event driven and ignores keys unless the player is aiming.
//   5. while aiming: shoulder swap by keyboard key / gamepad button, the pivot is only written while something moves.

#define THIRD_PERSON_ONFOOT_AIMING_METADATA 0xBB570E9E

// [General] Log = 0 (default): no log at all
static bool g_logEnabled = false;

#undef LOG
#define LOG( ... ) do { if ( g_logEnabled ) Utility::g_logfile.Write( __VA_ARGS__ ); } while ( 0 )

// ---------------------------------------------------------------------------------------------
// Supported builds
// ---------------------------------------------------------------------------------------------
struct SupportedBuild {
    int gameVersion;   // value returned by getGameVersion()
    DWORD imageSize;   // SizeOfImage of the game exe
};

static const SupportedBuild SUPPORTED_BUILDS[] = {
    { 1012, 0x5B45200 },   // GTA V Enhanced, Steam (ScriptHookV: VER_EN_1_0_1158_13)
};

static const uintptr_t PIVOT_OFFSET = 0xF0;                         // vec3 pivot inside the aim camera metadata (this build)
static const unsigned int AIM_FROM_COVER_METADATA = 0xD2B17AE4;     // never touched
static const Hash GROUP_SNIPER = 0xB7BBD827;                        // sniper rifles keep the vanilla camera

static const DWORD IDLE_POLL_MS = 50;      // aim flag polling period while the mod has nothing to do
static const DWORD REFRESH_MS = 1000;      // while aiming and nothing moves, the pivot is re-written this often (safety)
static const DWORD DEVICE_POLL_MS = 100;   // last-used-input-device polling period while aiming (gamepad detection)

// ---------------------------------------------------------------------------------------------
// Settings (read once at startup)
// ---------------------------------------------------------------------------------------------
struct CConfigSettings {
    float fCamYOffset = -0.54f;           // [Camera] ForwardOffset
    float fCamZOffset = -0.022f;          // [Camera] VerticalOffset
    float fCamLerpDuration = 0.3f;        // [Camera] SwapDuration
    float fCamLerpExtent = 0.7f;          // [Camera] LerpExtent
    float fCamForwardLerpExtent = 1.5f;   // [Camera] ForwardLerpExtent
    float fExitEase = 0.4f;               // [Camera] ExitEase
    float fEnterEase = 0.f;               // [Camera] EnterEase
    int iNeighbourScanMB = 16;            // [Camera] NeighbourScanMB
    bool bSavePosition = true;            // [Camera] SavePosition
    bool bPadEnabled = true;              // [Gamepad] Enable
    int iPadControl = 36;                 // [Gamepad] Control (36 = INPUT_DUCK = L3)
    bool bPadBlockVanilla = true;         // [Gamepad] BlockVanilla
    int iPadDetect = 1;                   // [Gamepad] Detect (0 = off, 1 = auto, 2 = auto inverted)
} g_config;

static const int MAX_EXCLUDES = 16;
static unsigned int g_excludeHashes[MAX_EXCLUDES];   // [Camera] ExcludeHashes (+ the cover aim camera)
static int g_excludeCount = 0;

// other game controls fed by the same physical button as [Gamepad] Control. They are found the first time the button is
// pressed (they fire in the same frame) and blocked from then on, together with Control, while aiming.
static const int MAX_LEARNED = 32;
static int g_learned[MAX_LEARNED];
static int g_learnedCount = 0;
static bool g_learnDone = false;   // the list is known (from the ini cache or from the first press), no more scanning

volatile DWORD g_keyboardKey = VK_SHIFT;  // [Controls] Key, 0 = disabled (read from the keyboard thread)

volatile LONG g_toggleRequest = 0;        // set by the keyboard thread, consumed by the script thread

volatile bool g_aiming = false;           // set by the script thread: the keyboard handler ignores keys unless this is true

volatile bool g_active = false;           // the keyboard handler is inert until the mod is fully set up

// ---------------------------------------------------------------------------------------------
// Camera state
// ---------------------------------------------------------------------------------------------
static bool g_shifted = false;        // logical state: camera on the shifted shoulder?
static float g_curX = 0.f;            // currently applied horizontal offset
static float g_animFrom = 0.f;
static float g_animTo = 0.f;
static float g_animT = 1.f;           // 0..1, 1 = animation finished
static float g_animDuration = 0.3f;
static float g_weight = 0.f;          // 0 = vanilla pivot, 1 = full mod pivot (eased on aim exit / entry)
static bool g_resetPending = false;   // SavePosition = 0: forget the shoulder once the exit easing is done
static bool g_easing = false;         // the exit easing is running (aim is over, the pivot is moving back)
static bool g_vanillaWeapon = false;  // the current weapon (sniper) keeps the vanilla camera
static bool g_usingPad = true;        // cached result of the last-used-device check
static DWORD g_nextDeviceCheck = 0;
static DWORD g_nextRefresh = 0;

// ---------------------------------------------------------------------------------------------
// Metadata objects (found once at startup)
// ---------------------------------------------------------------------------------------------
static const int MAX_TARGETS = 128;

static uintptr_t g_targets[MAX_TARGETS];
static unsigned int g_hashes[MAX_TARGETS];
static float g_orig[MAX_TARGETS][3];      // vanilla pivot values
static int g_targetCount = 0;

static uintptr_t g_candidates[16];
static int g_candidateCount = 0;

static uintptr_t g_siblings[256];
static int g_siblingCount = 0;

static bool safeCopy( const uintptr_t address, void * out, const size_t size ) {

    __try {
        memcpy( out, reinterpret_cast<void*>( address ), size );
        return true;
    } __except ( EXCEPTION_EXECUTE_HANDLER ) {
        return false;
    }
}

static bool pokeMemory( const uintptr_t address, const void * data, const size_t size ) {

    __try {
        memcpy( reinterpret_cast<void*>( address ), data, size );
        return true;
    } __except ( EXCEPTION_EXECUTE_HANDLER ) {
        return false;
    }
}

static bool writeVec3( const uintptr_t metadata, const float x, const float y, const float z ) {

    __try {
        const auto p = reinterpret_cast<float*>( metadata + PIVOT_OFFSET );
        p[0] = x;
        p[1] = y;
        p[2] = z;
        return true;
    } __except ( EXCEPTION_EXECUTE_HANDLER ) {
        return false;
    }
}

// ---------------------------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------------------------

// Key names: "Shift", "F5", "N1", "Numpad0", "None", or a number like 0x10
static DWORD parseKey( const std::string & text, const DWORD defaultKey ) {

    if ( text.empty() ) return defaultKey;

    if ( _stricmp( text.c_str(), "none" ) == 0 ) return 0;

    char * end = nullptr;

    const unsigned long number = strtoul( text.c_str(), &end, 0 );

    if ( end && *end == '\0' ) return static_cast<DWORD>( number );

    for ( const auto & kv : virtualkey_map )
        if ( _stricmp( kv.first.c_str(), text.c_str() ) == 0 )
            return kv.second;

    return defaultKey;
}

// ScriptHookV reports Shift / Ctrl / Alt as the generic virtual key
static DWORD normalizeKey( const DWORD key ) {

    if ( key == 0xA0 || key == 0xA1 ) return VK_SHIFT;
    if ( key == 0xA2 || key == 0xA3 ) return VK_CONTROL;
    if ( key == 0xA4 || key == 0xA5 ) return VK_MENU;
    return key;
}

// [Cache] PadControl / PadBlock: the controls that belong to the same physical button as [Gamepad] Control,
// found the first time that button was pressed while aiming. "-" = the button has no other controls.
static void loadPadCache() {

    g_learnedCount = 0;
    g_learnDone = false;

    if ( !g_config.bPadEnabled || !g_config.bPadBlockVanilla ) {
        g_learnDone = true;   // nothing to block, nothing to learn
        return;
    }

    if ( ConfigParser::GetInt( "Cache", "PadControl", -1 ) != g_config.iPadControl ) return;

    const std::string list = ConfigParser::GetText( "Cache", "PadBlock", "" );

    if ( list.empty() ) return;

    const char * c = list.c_str();

    while ( *c && g_learnedCount < MAX_LEARNED ) {

        char * end = nullptr;

        const long v = strtol( c, &end, 10 );

        if ( end == c ) { c++; continue; }

        g_learned[g_learnedCount++] = static_cast<int>( v );

        c = end;
    }

    g_learnDone = true;
}

static void savePadCache() {

    std::string list;

    for ( int i = 0; i < g_learnedCount; i++ ) {

        if ( i ) list += ",";

        list += std::to_string( g_learned[i] );
    }

    if ( list.empty() ) list = "-";

    std::string control = std::to_string( g_config.iPadControl );

    ConfigParser::WriteText( "Cache", "PadControl", control );
    ConfigParser::WriteText( "Cache", "PadBlock", list );

    LOG( "Gamepad button %d: blocked controls [%s] saved to the ini cache", g_config.iPadControl, list.c_str() );
}

static void loadConfig() {

    g_config.fCamYOffset = ConfigParser::GetFloat( "Camera", "ForwardOffset", g_config.fCamYOffset );
    g_config.fCamZOffset = ConfigParser::GetFloat( "Camera", "VerticalOffset", g_config.fCamZOffset );
    g_config.fCamLerpDuration = ConfigParser::GetFloat( "Camera", "SwapDuration", g_config.fCamLerpDuration );
    g_config.fCamLerpExtent = ConfigParser::GetFloat( "Camera", "LerpExtent", g_config.fCamLerpExtent );
    g_config.fCamForwardLerpExtent = ConfigParser::GetFloat( "Camera", "ForwardLerpExtent", g_config.fCamForwardLerpExtent );
    g_config.bSavePosition = ConfigParser::GetInt( "Camera", "SavePosition", 1 ) != 0;
    g_config.fExitEase = ConfigParser::GetFloat( "Camera", "ExitEase", g_config.fExitEase );
    g_config.fEnterEase = ConfigParser::GetFloat( "Camera", "EnterEase", g_config.fEnterEase );
    g_config.iNeighbourScanMB = ConfigParser::GetInt( "Camera", "NeighbourScanMB", g_config.iNeighbourScanMB );

    if ( g_config.fCamLerpDuration < 0.01f ) g_config.fCamLerpDuration = 0.01f;
    if ( g_config.fExitEase < 0.f ) g_config.fExitEase = 0.f;
    if ( g_config.fEnterEase < 0.f ) g_config.fEnterEase = 0.f;
    if ( g_config.iNeighbourScanMB < 0 ) g_config.iNeighbourScanMB = 0;
    if ( g_config.iNeighbourScanMB > 256 ) g_config.iNeighbourScanMB = 256;

    // aim cameras that must stay vanilla: "0x12345678, 0x9ABCDEF0"
    g_excludeCount = 0;
    g_excludeHashes[g_excludeCount++] = AIM_FROM_COVER_METADATA;

    {
        const std::string list = ConfigParser::GetText( "Camera", "ExcludeHashes", "" );

        const char * c = list.c_str();

        while ( *c && g_excludeCount < MAX_EXCLUDES ) {

            char * end = nullptr;

            const unsigned long v = strtoul( c, &end, 0 );

            if ( end == c ) { c++; continue; }

            g_excludeHashes[g_excludeCount++] = static_cast<unsigned int>( v );

            c = end;
        }
    }

    g_keyboardKey = normalizeKey( parseKey( ConfigParser::GetText( "Controls", "Key", "Shift" ), VK_SHIFT ) );

    g_config.bPadEnabled = ConfigParser::GetInt( "Gamepad", "Enable", 1 ) != 0;
    g_config.iPadControl = ConfigParser::GetInt( "Gamepad", "Control", 36 );
    g_config.bPadBlockVanilla = ConfigParser::GetInt( "Gamepad", "BlockVanilla", 1 ) != 0;
    g_config.iPadDetect = ConfigParser::GetInt( "Gamepad", "Detect", 1 );

    loadPadCache();
}

// ---------------------------------------------------------------------------------------------
// Finding the aim camera metadata object: [vtable ptr into the exe] [hashKey dword] ...
// ---------------------------------------------------------------------------------------------
static void scanChunkForHash( const uintptr_t start, const uintptr_t end, const unsigned int hash, const uintptr_t modBase, const uintptr_t modEnd ) {

    __try {
        for ( uintptr_t p = ( start + 7 ) & ~static_cast<uintptr_t>( 7 ); p + 16 <= end; p += 8 ) {

            if ( *reinterpret_cast<unsigned int*>( p + 8 ) != hash ) continue;

            const uintptr_t vptr = *reinterpret_cast<uintptr_t*>( p );

            if ( vptr < modBase || vptr >= modEnd ) continue;

            if ( g_candidateCount < 16 )
                g_candidates[g_candidateCount++] = p;
        }
    } __except ( EXCEPTION_EXECUTE_HANDLER ) {
    }
}

static bool getExeRange( uintptr_t & modBase, uintptr_t & modEnd ) {

    MODULEINFO mi = {};

    if ( !GetModuleInformation( GetCurrentProcess(), GetModuleHandle( nullptr ), &mi, sizeof( mi ) ) )
        return false;

    modBase = reinterpret_cast<uintptr_t>( mi.lpBaseOfDll );

    modEnd = modBase + mi.SizeOfImage;

    return true;
}

static bool pivotLooksValid( const float * v ) {

    return std::isfinite( v[0] ) && std::isfinite( v[1] ) && std::isfinite( v[2] ) &&
           std::fabs( v[0] ) < 10.f && std::fabs( v[1] ) < 10.f && std::fabs( v[2] ) < 10.f;
}

static void addTarget( const uintptr_t object, const unsigned int hash, const float * pivot ) {

    g_targets[g_targetCount] = object;
    g_hashes[g_targetCount] = hash;
    g_orig[g_targetCount][0] = pivot[0];
    g_orig[g_targetCount][1] = pivot[1];
    g_orig[g_targetCount][2] = pivot[2];
    g_targetCount++;
}

static bool acceptCandidate( const uintptr_t object ) {

    float v[3];

    if ( g_targetCount >= MAX_TARGETS || !safeCopy( object + PIVOT_OFFSET, v, sizeof( v ) ) || !pivotLooksValid( v ) ) {

        LOG( "Candidate 0x%llX rejected", ( unsigned long long )object );
        return false;
    }

    addTarget( object, THIRD_PERSON_ONFOOT_AIMING_METADATA, v );

    return true;
}

// ---------------------------------------------------------------------------------------------
// Search cache. The object lives in one big heap block. The block address and the position of the object inside it
// change on every launch, but the block SIZE does not, so only that is stored in the [Cache] section of the ini.
// With a valid cache only blocks of about that size are scanned instead of the whole heap.
// ---------------------------------------------------------------------------------------------
static const unsigned long long ARENA_TOLERANCE = 0x4000000;   // 64 MB

static bool readCacheValue( const char * key, unsigned long long & out ) {

    const std::string text = ConfigParser::GetText( "Cache", key, "" );

    if ( text.empty() ) return false;

    out = _strtoui64( text.c_str(), nullptr, 0 );

    return true;
}

static void writeCacheValue( const char * key, const unsigned long long value ) {

    char buf[32];

    sprintf_s( buf, "0x%llX", value );

    std::string text = buf;

    ConfigParser::WriteText( "Cache", key, text );
}

// returns the remembered block size, or 0 if there is no usable cache for this build
static unsigned long long loadCachedArenaSize( const int version, const DWORD imageSize ) {

    unsigned long long cVersion = 0, cImage = 0, cArena = 0;

    if ( !readCacheValue( "GameVersion", cVersion ) || !readCacheValue( "ImageSize", cImage ) || !readCacheValue( "ArenaSize", cArena ) )
        return 0;

    if ( cVersion != static_cast<unsigned long long>( version ) || cImage != imageSize )
        return 0;

    return cArena;
}

// writes the block size of the found object to the ini (nothing is written when it is already stored)
static void saveCache( const int version, const DWORD imageSize, const uintptr_t object, const unsigned long long cachedArena ) {

    MEMORY_BASIC_INFORMATION mbi = {};

    if ( !VirtualQuery( reinterpret_cast<void*>( object ), &mbi, sizeof( mbi ) ) ) return;

    const auto allocBase = reinterpret_cast<uintptr_t>( mbi.AllocationBase );

    MEMORY_BASIC_INFORMATION first = {};

    if ( !VirtualQuery( reinterpret_cast<void*>( allocBase ), &first, sizeof( first ) ) ) return;

    // the object has to be inside the first region of its allocation
    if ( first.BaseAddress != first.AllocationBase || first.Type != MEM_PRIVATE || first.Protect != PAGE_READWRITE ||
         object < allocBase || object >= allocBase + first.RegionSize )
        return;

    if ( first.RegionSize == cachedArena ) return;

    writeCacheValue( "GameVersion", static_cast<unsigned long long>( version ) );
    writeCacheValue( "ImageSize", imageSize );
    writeCacheValue( "ArenaSize", first.RegionSize );

    LOG( "Cache written to the ini: block size 0x%llX", ( unsigned long long )first.RegionSize );
}

// scans [start, end) in chunks and yields to the game between chunks
static void scanRangeForHash( const uintptr_t start, const uintptr_t end, const uintptr_t modBase, const uintptr_t modEnd ) {

    const uintptr_t chunkSize = 16 * 1024 * 1024;

    for ( uintptr_t s = start; s < end; s += chunkSize ) {

        const auto e = s + chunkSize < end ? s + chunkSize : end;

        scanChunkForHash( s, e, THIRD_PERSON_ONFOOT_AIMING_METADATA, modBase, modEnd );

        WAIT( 0 );   // do not freeze the game while scanning
    }
}

// cachedArena != 0: only blocks of about that size, 0: the whole heap
static void scanHeap( const unsigned long long cachedArena, const uintptr_t modBase, const uintptr_t modEnd ) {

    SYSTEM_INFO si;
    GetSystemInfo( &si );

    const auto maxAddr = reinterpret_cast<uintptr_t>( si.lpMaximumApplicationAddress );

    uintptr_t addr = 0x10000;

    while ( addr < maxAddr ) {

        MEMORY_BASIC_INFORMATION mbi = {};

        if ( !VirtualQuery( reinterpret_cast<void*>( addr ), &mbi, sizeof( mbi ) ) ) break;

        const auto regionStart = reinterpret_cast<uintptr_t>( mbi.BaseAddress );

        const auto regionEnd = regionStart + mbi.RegionSize;

        bool wanted = mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && mbi.Protect == PAGE_READWRITE;

        if ( wanted && cachedArena != 0 ) {

            const unsigned long long size = mbi.RegionSize;

            const unsigned long long diff = size > cachedArena ? size - cachedArena : cachedArena - size;

            wanted = mbi.BaseAddress == mbi.AllocationBase && diff <= ARENA_TOLERANCE;
        }

        if ( wanted )
            scanRangeForHash( regionStart, regionEnd, modBase, modEnd );

        if ( regionEnd <= addr ) break;

        addr = regionEnd;
    }
}

static bool locateMetadata( const int version ) {

    uintptr_t modBase, modEnd;

    if ( !getExeRange( modBase, modEnd ) ) return false;

    const DWORD imageSize = static_cast<DWORD>( modEnd - modBase );

    g_targetCount = 0;

    const unsigned long long cachedArena = loadCachedArenaSize( version, imageSize );

    if ( cachedArena != 0 ) {

        const DWORD t0 = GetTickCount();

        g_candidateCount = 0;

        scanHeap( cachedArena, modBase, modEnd );

        for ( int i = 0; i < g_candidateCount; i++ )
            acceptCandidate( g_candidates[i] );

        LOG( "Cached block search (block 0x%llX): %d object(s) in %u ms", cachedArena, g_targetCount, ( unsigned )( GetTickCount() - t0 ) );

        if ( g_targetCount > 0 ) {
            saveCache( version, imageSize, g_targets[0], cachedArena );
            return true;
        }
    }

    // no cache yet (first launch) or it did not match: the whole heap, spread over many frames
    LOG( "Scanning the whole heap" );

    const DWORD t1 = GetTickCount();

    g_candidateCount = 0;

    g_targetCount = 0;

    scanHeap( 0, modBase, modEnd );

    for ( int i = 0; i < g_candidateCount; i++ )
        acceptCandidate( g_candidates[i] );

    LOG( "Heap scan finished: %d object(s) in %u ms", g_targetCount, ( unsigned )( GetTickCount() - t1 ) );

    if ( g_targetCount > 0 )
        saveCache( version, imageSize, g_targets[0], 0 );

    return g_targetCount > 0;
}

// ---------------------------------------------------------------------------------------------
// Other aim cameras (shotgun, RPG, grenades ...): separate objects of the same class (same vtable pointer),
// allocated next to the main one, so only its surroundings are scanned.
// ---------------------------------------------------------------------------------------------
static void scanNeighbours( const uintptr_t start, const uintptr_t end, const uintptr_t vptr, const uintptr_t self ) {

    __try {
        for ( uintptr_t p = ( start + 7 ) & ~static_cast<uintptr_t>( 7 ); p + 0x100 <= end; p += 8 ) {

            if ( p == self || *reinterpret_cast<uintptr_t*>( p ) != vptr ) continue;

            const unsigned int hash = *reinterpret_cast<unsigned int*>( p + 8 );

            if ( hash == 0 || hash == THIRD_PERSON_ONFOOT_AIMING_METADATA ) continue;

            if ( g_siblingCount < 256 )
                g_siblings[g_siblingCount++] = p;
        }
    } __except ( EXCEPTION_EXECUTE_HANDLER ) {
    }
}

static bool isExcludedHash( const unsigned int hash ) {

    for ( int i = 0; i < g_excludeCount; i++ )
        if ( g_excludeHashes[i] == hash ) return true;

    return false;
}

static void findSiblings() {

    if ( g_targetCount == 0 || g_config.iNeighbourScanMB == 0 ) return;

    const uintptr_t primary = g_targets[0];

    uintptr_t vptr = 0;

    MEMORY_BASIC_INFORMATION mbi = {};

    if ( !safeCopy( primary, &vptr, sizeof( vptr ) ) || !VirtualQuery( reinterpret_cast<void*>( primary ), &mbi, sizeof( mbi ) ) )
        return;

    const uintptr_t radius = static_cast<uintptr_t>( g_config.iNeighbourScanMB ) * 1024 * 1024;

    const uintptr_t regionStart = reinterpret_cast<uintptr_t>( mbi.BaseAddress );

    const uintptr_t regionEnd = regionStart + mbi.RegionSize;

    const uintptr_t start = primary - regionStart > radius ? primary - radius : regionStart;

    const uintptr_t end = regionEnd - primary > radius ? primary + radius : regionEnd;

    g_siblingCount = 0;

    scanNeighbours( start, end, vptr, primary );

    int used = 0;

    for ( int i = 0; i < g_siblingCount && g_targetCount < MAX_TARGETS; i++ ) {

        const uintptr_t object = g_siblings[i];

        unsigned int hash = 0;

        float v[3];

        if ( !safeCopy( object + 8, &hash, sizeof( hash ) ) || !safeCopy( object + PIVOT_OFFSET, v, sizeof( v ) ) || !pivotLooksValid( v ) )
            continue;

        if ( isExcludedHash( hash ) ) {
            LOG( "Camera 0x%08X excluded", hash );
            continue;
        }

        addTarget( object, hash, v );
        used++;
    }

    LOG( "Neighbour scan (+-%d MB): %d same-class object(s), %d used, %d target(s) in total", g_config.iNeighbourScanMB, g_siblingCount, used, g_targetCount );
}

// ---------------------------------------------------------------------------------------------
// [Experimental] Floats = 0xB4:1.0, 0xC0:0.5     Bytes = 0xB0:1     (pokes into the aim camera objects at startup)
// An empty value costs nothing.
// ---------------------------------------------------------------------------------------------
static void applyPokes( const char * key, const bool isFloat ) {

    const std::string list = ConfigParser::GetText( "Experimental", key, "" );

    const char * c = list.c_str();

    while ( *c ) {

        char * end = nullptr;

        const unsigned long offset = strtoul( c, &end, 0 );

        if ( end == c ) { c++; continue; }

        if ( *end != ':' ) { c = end; continue; }

        c = end + 1;

        float fv = 0.f;
        unsigned long iv = 0;

        if ( isFloat ) fv = strtof( c, &end ); else iv = strtoul( c, &end, 0 );

        if ( end == c ) continue;

        c = end;

        for ( int i = 0; i < g_targetCount; i++ ) {

            const uintptr_t address = g_targets[i] + offset;

            bool ok;

            if ( isFloat ) ok = pokeMemory( address, &fv, sizeof( fv ) );
            else { const unsigned char b = static_cast<unsigned char>( iv ); ok = pokeMemory( address, &b, 1 ); }

            LOG( "Poke %s +0x%lX = %g on 0x%llX: %s", isFloat ? "float" : "byte", offset, isFloat ? ( double )fv : ( double )iv,
                 ( unsigned long long )g_targets[i], ok ? "ok" : "FAILED" );
        }
    }
}

// Log = 1 only: the first 0x140 bytes of the main object (to look for fields like the bounding box scale override)
static void dumpMainObject() {

    if ( !g_logEnabled || g_targetCount == 0 ) return;

    unsigned int d[0x140 / 4];

    if ( !safeCopy( g_targets[0], d, sizeof( d ) ) ) return;

    LOG( "Dump of the main object 0x%llX:", ( unsigned long long )g_targets[0] );

    for ( int i = 2; i < 0x140 / 4; i++ ) {

        float f;

        memcpy( &f, &d[i], 4 );

        LOG( "  +0x%03X  %08X  %g", i * 4, d[i], std::isfinite( f ) ? ( double )f : 0.0 );
    }
}

// ---------------------------------------------------------------------------------------------
// Camera logic
// ---------------------------------------------------------------------------------------------

// advances the swap animation, returns the current forward bump
static float updateAnimation( const float frameTime ) {

    if ( g_animT >= 1.f ) {
        g_curX = g_animTo;
        return 0.f;
    }

    g_animT += frameTime / g_animDuration;

    if ( g_animT > 1.f ) g_animT = 1.f;

    float s = 0.f;

    Math::smoothStep( 0.0f, 1.0f, g_animT, s );

    g_curX = g_animFrom + ( g_animTo - g_animFrom ) * s;

    // the camera swings forward while it crosses over and comes back (same shape as the original mod)
    return g_config.fCamForwardLerpExtent * ( g_animT < 0.5f ? s : 1.f - s );
}

static void startSwap( const float from, const float to, const float duration ) {

    g_animFrom = from;
    g_animTo = to;
    g_animT = 0.f;
    g_animDuration = duration < 0.01f ? 0.01f : duration;
}

// writes the pivot (relative to each object's own vanilla pivot, blended with vanilla by g_weight) into every target.
// Objects that cannot be written are dropped.
static void applyOffset( const float bump ) {

    float e = 0.f;

    Math::smoothStep( 0.0f, 1.0f, g_weight, e );

    const float dx = g_curX * e;
    const float dy = ( g_config.fCamYOffset + bump ) * e;
    const float dz = g_config.fCamZOffset * e;

    for ( int i = 0; i < g_targetCount; i++ ) {

        const float * o = g_orig[i];

        if ( !writeVec3( g_targets[i], o[0] + dx, o[1] + dy, o[2] + dz ) ) {

            LOG( "[ERROR] Writing to 0x%llX failed - dropped", ( unsigned long long )g_targets[i] );

            g_targets[i] = g_targets[g_targetCount - 1];
            g_hashes[i] = g_hashes[g_targetCount - 1];
            memcpy( g_orig[i], g_orig[g_targetCount - 1], sizeof( g_orig[i] ) );

            g_targetCount--;

            i--;
        }
    }
}

static void restoreVanilla() {

    for ( int i = 0; i < g_targetCount; i++ )
        writeVec3( g_targets[i], g_orig[i][0], g_orig[i][1], g_orig[i][2] );
}

static void resetShoulderState() {

    g_shifted = false;
    g_curX = 0.f;
    g_animFrom = 0.f;
    g_animTo = 0.f;
    g_animT = 1.f;
}

static void toggleShoulder() {

    g_shifted = !g_shifted;

    startSwap( g_curX, g_shifted ? -g_config.fCamLerpExtent : 0.f, g_config.fCamLerpDuration );
}

// ---------------------------------------------------------------------------------------------
// Weapon check: only done when aiming starts (one native), the weapon -> group lookup only when the weapon changed
// ---------------------------------------------------------------------------------------------
static bool weaponKeepsVanilla() {

    static Hash lastWeapon = 0;
    static bool lastResult = false;

    Hash weapon = 0;

    if ( !WEAPON::GET_CURRENT_PED_WEAPON( PLAYER::PLAYER_PED_ID(), &weapon, TRUE ) )
        return lastResult;

    if ( weapon != lastWeapon ) {

        lastWeapon = weapon;

        const Hash group = WEAPON::GET_WEAPONTYPE_GROUP( weapon );

        lastResult = group == GROUP_SNIPER;

        LOG( "Weapon 0x%08X group 0x%08X: %s", ( unsigned )weapon, ( unsigned )group, lastResult ? "vanilla camera" : "shoulder swap" );
    }

    return lastResult;
}

// ---------------------------------------------------------------------------------------------
// Gamepad (only called while aiming, and only when [Gamepad] Enable = 1):
// the button swaps the shoulder, its vanilla action is blocked
// ---------------------------------------------------------------------------------------------
// the button was just pressed: every other control that fires in the same frame belongs to the same physical button.
// They are blocked right now (this frame, before the game reacts) and remembered. Look, move, attack and aim are never touched.
static void learnAliases() {

    static const int KEEP[] = { 1, 2, 3, 4, 5, 6, 24, 25, 30, 31, 32, 33, 34, 35, 257 };

    for ( int c = 0; c < 360 && g_learnedCount < MAX_LEARNED; c++ ) {

        if ( c == g_config.iPadControl ) continue;

        bool skip = false;

        for ( const int k : KEEP )
            if ( k == c ) { skip = true; break; }

        for ( int i = 0; i < g_learnedCount && !skip; i++ )
            if ( g_learned[i] == c ) skip = true;

        if ( skip ) continue;

        if ( CONTROLS::IS_CONTROL_JUST_PRESSED( 0, c ) || CONTROLS::IS_DISABLED_CONTROL_JUST_PRESSED( 0, c ) ) {

            g_learned[g_learnedCount++] = c;

            CONTROLS::DISABLE_CONTROL_ACTION( 0, c, TRUE );

            LOG( "Gamepad button %d: also blocking control %d", g_config.iPadControl, c );
        }
    }
}

static void handleGamepad( const DWORD now ) {

    if ( g_config.iPadDetect != 0 ) {

        // last used input device, refreshed a few times per second only
        if ( now >= g_nextDeviceCheck ) {

            g_nextDeviceCheck = now + DEVICE_POLL_MS;

            const bool raw = invoke<BOOL>( 0xA571D46727E2B718, 2 ) != 0;   // 1 = keyboard/mouse, 0 = gamepad

            g_usingPad = g_config.iPadDetect == 1 ? !raw : raw;
        }

        if ( !g_usingPad ) return;
    }

    if ( g_config.bPadBlockVanilla ) {

        CONTROLS::DISABLE_CONTROL_ACTION( 0, g_config.iPadControl, TRUE );

        for ( int i = 0; i < g_learnedCount; i++ )
            CONTROLS::DISABLE_CONTROL_ACTION( 0, g_learned[i], TRUE );
    }

    if ( CONTROLS::IS_CONTROL_JUST_PRESSED( 0, g_config.iPadControl ) || CONTROLS::IS_DISABLED_CONTROL_JUST_PRESSED( 0, g_config.iPadControl ) ) {

        // first press ever for this button: find its other controls once and remember them in the ini
        if ( !g_learnDone ) {
            g_learnDone = true;
            learnAliases();
            savePadCache();
        }

        toggleShoulder();
    }
}

// ---------------------------------------------------------------------------------------------
// Main loop
// ---------------------------------------------------------------------------------------------
static void onAimStart( const DWORD now ) {

    g_aiming = true;

    InterlockedExchange( &g_toggleRequest, 0 );

    g_nextDeviceCheck = 0;

    g_vanillaWeapon = weaponKeepsVanilla();

    if ( g_vanillaWeapon ) {

        // sniper: put the objects back to vanilla and leave everything alone
        g_easing = false;
        g_weight = 0.f;
        restoreVanilla();
        return;
    }

    if ( g_easing ) {

        g_easing = false;

        if ( g_resetPending ) {

            // aimed again before the exit easing of a "do not save position" session finished: slide back to vanilla
            g_resetPending = false;
            g_shifted = false;
            startSwap( g_curX, 0.f, g_config.fCamLerpDuration );
        }
    }

    if ( g_config.fEnterEase <= 0.f ) g_weight = 1.f;

    applyOffset( 0.f );

    g_nextRefresh = now + REFRESH_MS;
}

static void aimFrame( const DWORD now ) {

    // keyboard requests come from another thread
    if ( InterlockedExchange( &g_toggleRequest, 0 ) != 0 )
        toggleShoulder();

    if ( g_config.bPadEnabled )
        handleGamepad( now );

    const bool ramping = g_weight < 1.f;

    if ( g_animT < 1.f || ramping ) {

        const float frameTime = GAMEPLAY::GET_FRAME_TIME();

        if ( ramping ) {
            g_weight += frameTime / g_config.fEnterEase;
            if ( g_weight > 1.f ) g_weight = 1.f;
        }

        applyOffset( updateAnimation( frameTime ) );

        g_nextRefresh = now + REFRESH_MS;
    }

    else if ( now >= g_nextRefresh ) {

        // nothing moves: the game keeps the written values, this is only a slow safety refresh
        applyOffset( 0.f );

        g_nextRefresh = now + REFRESH_MS;
    }
}

static void onAimEnd() {

    g_aiming = false;

    InterlockedExchange( &g_toggleRequest, 0 );

    if ( g_vanillaWeapon ) {
        g_vanillaWeapon = false;
        return;
    }

    // SavePosition = 1 and ExitEase = 0: the pivot is simply left where it is
    g_easing = g_weight > 0.f && ( g_config.fExitEase > 0.f || !g_config.bSavePosition );

    if ( !g_config.bSavePosition ) {

        if ( g_easing ) g_resetPending = true;
        else resetShoulderState();
    }
}

// the pivot keeps moving back to vanilla while the game blends the aim camera out
static void easeFrame() {

    const float frameTime = GAMEPLAY::GET_FRAME_TIME();

    if ( g_config.fExitEase > 0.f ) {
        g_weight -= frameTime / g_config.fExitEase;
        if ( g_weight < 0.f ) g_weight = 0.f;
    }

    else
        g_weight = 0.f;

    applyOffset( updateAnimation( frameTime ) );

    if ( g_weight <= 0.f ) {

        g_easing = false;

        g_animT = 1.f;
        g_curX = g_animTo;

        if ( g_resetPending ) {
            g_resetPending = false;
            resetShoulderState();
        }
    }
}

static void mainLoop() {

    // the local player index does not change in single player (only the ped does), so it is read once
    const Player player = PLAYER::PLAYER_ID();

    bool wasAiming = false;

    while ( true ) {

        const bool aiming = PLAYER::IS_PLAYER_FREE_AIMING( player ) != 0;

        const DWORD now = GetTickCount();

        if ( aiming && !wasAiming ) onAimStart( now );

        else if ( !aiming && wasAiming ) onAimEnd();

        wasAiming = aiming;

        if ( aiming ) {

            if ( g_vanillaWeapon ) {
                WAIT( IDLE_POLL_MS );
                continue;
            }

            aimFrame( now );

            WAIT( 0 );
        }

        else if ( g_easing ) {

            easeFrame();

            WAIT( 0 );
        }

        else
            WAIT( IDLE_POLL_MS );

        if ( g_targetCount == 0 ) {
            LOG( "[ERROR] No camera object left to write to - mod stopped" );
            break;
        }
    }

    g_active = false;

    // never return from the script fiber
    while ( true ) WAIT( 60000 );
}

// ---------------------------------------------------------------------------------------------
// Entry points
// ---------------------------------------------------------------------------------------------
static bool isSupportedBuild( const int version ) {

    uintptr_t modBase, modEnd;

    if ( !getExeRange( modBase, modEnd ) ) return false;

    const DWORD imageSize = static_cast<DWORD>( modEnd - modBase );

    for ( const auto & build : SUPPORTED_BUILDS )
        if ( build.gameVersion == version && build.imageSize == imageSize )
            return true;

    return false;
}

void scriptMain() {

    const int version = static_cast<int>( getGameVersion() );

    // checked once: any unknown build is ignored silently
    if ( !isSupportedBuild( version ) )
        while ( true ) WAIT( 60000 );

    loadConfig();

    g_logEnabled = ConfigParser::GetInt( "General", "Log", 0 ) != 0;

    // every session starts with a fresh log (nothing is touched when logging is off)
    if ( g_logEnabled )
        Utility::g_logfile.Remove();

    LOG( "ShoulderCam starting. getGameVersion()=%d", version );

    bool loggedFailure = false;

    while ( !locateMetadata( version ) ) {

        if ( !loggedFailure ) {
            LOG( "[ERROR] Aim camera not found yet, retrying every 10 seconds" );
            loggedFailure = true;
        }

        WAIT( 10000 );
    }

    dumpMainObject();

    findSiblings();

    applyPokes( "Floats", true );

    applyPokes( "Bytes", false );

    LOG( "Ready: %d camera object(s), key=0x%X, pad=%d (control %d), savePosition=%d, exitEase=%.2f, enterEase=%.2f",
         g_targetCount, ( unsigned )g_keyboardKey, ( int )g_config.bPadEnabled, g_config.iPadControl, ( int )g_config.bSavePosition,
         g_config.fExitEase, g_config.fEnterEase );

    g_active = true;

    mainLoop();
}

void scriptKeyboardEvent( DWORD key, WORD repeats, BYTE scanCode, BOOL isExtended, BOOL isWithAlt, BOOL wasDownBefore, BOOL isUpNow ) {

    // event driven: nothing happens unless the mod is ready and the player is aiming
    if ( !g_active || !g_aiming || isUpNow || wasDownBefore ) return;

    const DWORD activationKey = g_keyboardKey;

    if ( activationKey != 0 && key == activationKey )
        InterlockedExchange( &g_toggleRequest, 1 );
}

BOOL APIENTRY DllMain( HMODULE hModule,
                       DWORD  ul_reason_for_call,
                       LPVOID lpReserved
                     ) {
    switch ( ul_reason_for_call ) {
    case DLL_PROCESS_ATTACH: {
        scriptRegister( hModule, scriptMain );
        keyboardHandlerRegister( scriptKeyboardEvent );
        break;
    }
    case DLL_PROCESS_DETACH: {
        scriptUnregister( hModule );
        keyboardHandlerUnregister( scriptKeyboardEvent );
        break;
    }
    }
    return TRUE;
}
