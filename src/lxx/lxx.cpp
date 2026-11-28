/*
Copyright 2020 Simon Geilfus

Permission is hereby granted, free of charge, to any person obtaining a copy of this software
and associated documentation files (the "Software"), to deal in the Software without restriction,
including without limitation the rights to use, copy, modify, merge, publish, distribute,
sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial
portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES
OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
*/
#include "lxx/lxx.h"

#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <stdexcept>

#if defined( LPP_ENABLED )
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "LivePP/API/x64/LPP_API_x64_CPP.h"
#endif

namespace lxx {

const char* toString( State state )
{
	switch( state ) {
		case State::Off: return "off";
		case State::Idle: return "idle";
		case State::Compiling: return "compiling";
		case State::Patched: return "patched";
		case State::Unchanged: return "unchanged";
		case State::Failed: return "failed";
	}
	return "off";
}

const char* toString( AgentKind kind )
{
	switch( kind ) {
		case AgentKind::None: return "none";
		case AgentKind::Default: return "default";
		case AgentKind::Synchronized: return "synchronized";
	}
	return "none";
}

#if defined( LPP_ENABLED )

namespace {

//! How long a reload with compile or link errors may stay silent before it counts as failed, for the case where Live++ ends it without the global end hook.
constexpr std::chrono::milliseconds kQuietFailure{ 2000 };

//! The process-wide agent and the hot reload state the hooks feed, under one mutex.
struct Global {
	std::mutex                                 mutex;
	std::condition_variable                    changed;
	std::unique_ptr<lpp::LppDefaultAgent>      defaultAgent;
	std::unique_ptr<lpp::LppSynchronizedAgent> synchronizedAgent;
	Status                                     status;
	bool                                       inReload = false;
	std::chrono::steady_clock::time_point      started, activity;

	Global() { status.version = LPP_VERSION; }

	~Global()
	{
		if( defaultAgent )
			lpp::LppDestroyDefaultAgent( defaultAgent.get() );
		if( synchronizedAgent )
			lpp::LppDestroySynchronizedAgent( synchronizedAgent.get() );
	}
};

Global& global()
{
	static Global g;
	return g;
}

//! UTF-8 of a wide string from Live++.
std::string utf8( const wchar_t* text )
{
	if( ! text || ! *text )
		return {};
	const int size = WideCharToMultiByte( CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr );
	std::string out( size > 0 ? size - 1 : 0, '\0' );
	if( size > 1 )
		WideCharToMultiByte( CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr );
	return out;
}

//! Appends a value to a list unless it is there already.
void addUnique( std::vector<std::string>& list, std::string value )
{
	for( const std::string& v : list )
		if( v == value )
			return;
	list.push_back( std::move( value ) );
}

//! Starts a reload batch on its first hook, under the lock: clears the previous outcome's lists.
void beginLocked( Global& g )
{
	if( g.inReload )
		return;
	g.inReload = true;
	g.started = std::chrono::steady_clock::now();
	g.status.state = State::Compiling;
	g.status.modules.clear();
	g.status.files.clear();
	g.status.compiled.clear();
	g.status.errors.clear();
	g.changed.notify_all();
}

//! Ends the batch in flight, under the lock: Failed with errors, Patched with patched modules, else Unchanged.
void finishLocked( Global& g )
{
	if( ! g.inReload )
		return;
	g.inReload = false;
	g.status.state = ! g.status.errors.empty() ? State::Failed : ! g.status.modules.empty() ? State::Patched : State::Unchanged;
	g.status.seconds = std::chrono::duration<double>( std::chrono::steady_clock::now() - g.started ).count();
	g.status.outcomes++;
	g.changed.notify_all();
}

//! Runs \a fn on the state under the lock, as a batch event, and wakes waiters.
template<typename Fn>
void onEvent( Fn&& fn )
{
	Global&                     g = global();
	std::lock_guard<std::mutex> lock( g.mutex );
	beginLocked( g );
	g.activity = std::chrono::steady_clock::now();
	fn( g );
	g.changed.notify_all();
}

void onConnection( void*, lpp::LppConnectionStatus status )
{
	Global&                     g = global();
	std::lock_guard<std::mutex> lock( g.mutex );
	switch( status ) {
		case lpp::LPP_CONNECTION_STATUS_SUCCESS: g.status.connection = "connected"; break;
		case lpp::LPP_CONNECTION_STATUS_FAILURE: g.status.connection = "failed"; break;
		case lpp::LPP_CONNECTION_STATUS_UNEXPECTED_VERSION_BLOB: g.status.connection = "unexpected version blob"; break;
		case lpp::LPP_CONNECTION_STATUS_VERSION_MISMATCH: g.status.connection = "version mismatch"; break;
		default: g.status.connection = "failed"; break;
	}
	g.changed.notify_all();
}

//! Records a fresh agent of \a kind under the lock.
void adoptedLocked( Global& g, AgentKind kind, bool automatic )
{
	g.status.agent = kind;
	g.status.autoInitialized = automatic;
	g.status.state = State::Idle;
	g.status.connection = "pending";
}

//! The error for a second agent of the other kind.
[[noreturn]] void throwKindMismatch( const Global& g, AgentKind wanted )
{
	std::string text = std::string( "Live++ already runs a " ) + toString( g.status.agent ) + " agent";
	if( g.status.autoInitialized )
		text += " created by lxx/autoinit.h; define LXX_NO_AUTOINIT on this target to create a " + std::string( toString( wanted ) ) + " agent yourself";
	throw std::logic_error( text );
}

template<typename Agent, typename Create, typename Valid>
Agent& createAgent( std::unique_ptr<Agent>& slot, AgentKind kind, bool automatic, const std::filesystem::path& lppPath, Create&& create, Valid&& valid )
{
	Global&                      g = global();
	std::unique_lock<std::mutex> lock( g.mutex );
	if( slot )
		return *slot;
	if( g.status.agent != AgentKind::None )
		throwKindMismatch( g, kind );
	lock.unlock();
	auto agent = std::make_unique<Agent>( create() );
	if( ! valid( agent.get() ) )
		throw std::runtime_error( "Failed to initialize the Live++ " + std::string( toString( kind ) ) + " agent from " + lppPath.string() );
	lock.lock();
	if( slot )
		return *slot;
	slot = std::move( agent );
	adoptedLocked( g, kind, automatic );
	lock.unlock();
	slot->OnConnection( nullptr, &onConnection );
	slot->EnableModule( lpp::LppGetCurrentModulePath(), lpp::LPP_MODULES_OPTION_ALL_IMPORT_MODULES, nullptr, nullptr );
	return *slot;
}

lpp::LppDefaultAgent& makeDefault( bool automatic, const lpp::LppProjectPreferences* prefs, const std::filesystem::path* prefsPath, const std::filesystem::path& lppPath )
{
	return createAgent( global().defaultAgent, AgentKind::Default, automatic, lppPath,
		[&] { return prefsPath ? lpp::LppCreateDefaultAgentWithPreferencesFromFile( nullptr, lppPath.wstring().c_str(), prefsPath->wstring().c_str() ) : lpp::LppCreateDefaultAgentWithPreferences( nullptr, lppPath.wstring().c_str(), prefs ); },
		[]( const lpp::LppDefaultAgent* a ) { return lpp::LppIsValidDefaultAgent( a ); } );
}

lpp::LppSynchronizedAgent& makeSynchronized( const lpp::LppProjectPreferences* prefs, const std::filesystem::path* prefsPath, const std::filesystem::path& lppPath )
{
	return createAgent( global().synchronizedAgent, AgentKind::Synchronized, false, lppPath,
		[&] { return prefsPath ? lpp::LppCreateSynchronizedAgentWithPreferencesFromFile( nullptr, lppPath.wstring().c_str(), prefsPath->wstring().c_str() ) : lpp::LppCreateSynchronizedAgentWithPreferences( nullptr, lppPath.wstring().c_str(), prefs ); },
		[]( const lpp::LppSynchronizedAgent* a ) { return lpp::LppIsValidSynchronizedAgent( a ); } );
}

} // namespace

lpp::LppDefaultAgent& initDefaultAgent( const lpp::LppProjectPreferences* projectPreferences, const std::filesystem::path& lppPath )
{
	return makeDefault( false, projectPreferences, nullptr, lppPath );
}

lpp::LppDefaultAgent& initDefaultAgent( const std::filesystem::path& projectPreferencesPath, const std::filesystem::path& lppPath )
{
	return makeDefault( false, nullptr, &projectPreferencesPath, lppPath );
}

lpp::LppSynchronizedAgent& initSynchronizedAgent( const lpp::LppProjectPreferences* projectPreferences, const std::filesystem::path& lppPath )
{
	return makeSynchronized( projectPreferences, nullptr, lppPath );
}

lpp::LppSynchronizedAgent& initSynchronizedAgent( const std::filesystem::path& projectPreferencesPath, const std::filesystem::path& lppPath )
{
	return makeSynchronized( nullptr, &projectPreferencesPath, lppPath );
}

bool isInitialized()
{
	return agentKind() != AgentKind::None;
}

AgentKind agentKind()
{
	Global&                     g = global();
	std::lock_guard<std::mutex> lock( g.mutex );
	return g.status.agent;
}

lpp::LppDefaultAgent& defaultAgent()
{
	if( ! global().defaultAgent )
		throw std::logic_error( "no Live++ default agent: call lxx::initDefaultAgent first" );
	return *global().defaultAgent;
}

lpp::LppSynchronizedAgent& synchronizedAgent()
{
	if( ! global().synchronizedAgent )
		throw std::logic_error( "no Live++ synchronized agent: call lxx::initSynchronizedAgent first" );
	return *global().synchronizedAgent;
}

bool wantsReload( bool synchronizeWithCompilation )
{
	return synchronizedAgent().WantsReload( synchronizeWithCompilation ? lpp::LPP_RELOAD_OPTION_SYNCHRONIZE_WITH_COMPILATION_AND_RELOAD : lpp::LPP_RELOAD_OPTION_SYNCHRONIZE_WITH_RELOAD );
}

void reload( bool waitUntilChangesAreApplied )
{
	synchronizedAgent().Reload( waitUntilChangesAreApplied ? lpp::LPP_RELOAD_BEHAVIOUR_WAIT_UNTIL_CHANGES_ARE_APPLIED : lpp::LPP_RELOAD_BEHAVIOUR_CONTINUE_EXECUTION );
}

bool wantsRestart()
{
	return synchronizedAgent().WantsRestart();
}

void restart()
{
	synchronizedAgent().Restart( lpp::LPP_RESTART_BEHAVIOUR_INSTANT_TERMINATION, 0u, nullptr );
}

uint64_t scheduleReload()
{
	Global&  g = global();
	uint64_t outcomes = 0;
	{
		std::lock_guard<std::mutex> lock( g.mutex );
		if( g.status.agent == AgentKind::None )
			throw std::logic_error( "no Live++ agent: nothing to reload" );
		outcomes = g.status.outcomes;
		g.status.scheduled++;
	}
	if( g.defaultAgent )
		g.defaultAgent->ScheduleReload();
	else
		g.synchronizedAgent->ScheduleReload();
	return outcomes;
}

Status status()
{
	Global&                     g = global();
	std::lock_guard<std::mutex> lock( g.mutex );
	if( g.inReload && ! g.status.errors.empty() && std::chrono::steady_clock::now() - g.activity >= kQuietFailure )
		finishLocked( g );
	return g.status;
}

std::optional<Status> waitForOutcome( uint64_t outcomes, std::chrono::milliseconds timeout )
{
	Global&                      g = global();
	std::unique_lock<std::mutex> lock( g.mutex );
	const auto                   end = std::chrono::steady_clock::now() + timeout;
	while( g.status.outcomes <= outcomes ) {
		const auto now = std::chrono::steady_clock::now();
		if( g.inReload && ! g.status.errors.empty() && now - g.activity >= kQuietFailure ) {
			finishLocked( g );
			break;
		}
		if( now >= end )
			return std::nullopt;
		g.changed.wait_for( lock, std::min<std::chrono::steady_clock::duration>( end - now, std::chrono::milliseconds( 100 ) ) );
	}
	return g.status;
}

bool autoInit() noexcept
{
	try {
		const char* off = std::getenv( "LXX_AUTOINIT" );
		if( off && std::string( off ) == "0" )
			return false;
		std::filesystem::path prefs;
		if( const char* env = std::getenv( "LXX_PREFERENCES" ); env && *env )
			prefs = std::filesystem::u8path( env );
		else {
			std::error_code ec;
			std::filesystem::path local = std::filesystem::path( lpp::LppGetCurrentModulePath() ).parent_path() / "lxx_preferences.json";
			if( std::filesystem::is_regular_file( local, ec ) )
				prefs = local;
		}
		makeDefault( true, nullptr, prefs.empty() ? nullptr : &prefs, LPP_PATH );
		return true;
	}
	catch( ... ) {
		return false;
	}
}

#else

namespace {
//! The error every agent call raises in a configuration without Live++.
[[noreturn]] void notEnabled()
{
	throw std::logic_error( "this build does not carry Live++ (LPP_ENABLED is not defined in this configuration)" );
}
}

lpp::LppDefaultAgent& initDefaultAgent( const lpp::LppProjectPreferences*, const std::filesystem::path& ) { notEnabled(); }
lpp::LppDefaultAgent& initDefaultAgent( const std::filesystem::path&, const std::filesystem::path& ) { notEnabled(); }
lpp::LppSynchronizedAgent& initSynchronizedAgent( const lpp::LppProjectPreferences*, const std::filesystem::path& ) { notEnabled(); }
lpp::LppSynchronizedAgent& initSynchronizedAgent( const std::filesystem::path&, const std::filesystem::path& ) { notEnabled(); }
bool isInitialized() { return false; }
AgentKind agentKind() { return AgentKind::None; }
lpp::LppDefaultAgent& defaultAgent() { notEnabled(); }
lpp::LppSynchronizedAgent& synchronizedAgent() { notEnabled(); }
bool wantsReload( bool ) { notEnabled(); }
void reload( bool ) { notEnabled(); }
bool wantsRestart() { notEnabled(); }
void restart() { notEnabled(); }
uint64_t scheduleReload() { notEnabled(); }
Status status() { return Status(); }
std::optional<Status> waitForOutcome( uint64_t, std::chrono::milliseconds ) { return std::nullopt; }
bool autoInit() noexcept { return false; }

#endif

} // namespace lxx

#if defined( LPP_ENABLED )

static void lxxGlobalStart( lpp::LppGlobalHotReloadStartHookId )
{
	lxx::onEvent( []( lxx::Global& ) {} );
}

static void lxxGlobalEnd( lpp::LppGlobalHotReloadEndHookId )
{
	lxx::Global&                g = lxx::global();
	std::lock_guard<std::mutex> lock( g.mutex );
	lxx::beginLocked( g );
	lxx::finishLocked( g );
}

static void lxxCompileStart( lpp::LppCompileStartHookId, const wchar_t* const, const wchar_t* const source )
{
	lxx::onEvent( [&]( lxx::Global& g ) { lxx::addUnique( g.status.compiled, lxx::utf8( source ) ); } );
}

static void lxxCompileError( lpp::LppCompileErrorHookId, const wchar_t* const module, const wchar_t* const source, const wchar_t* const output )
{
	lxx::onEvent( [&]( lxx::Global& g ) { g.status.errors.push_back( { "compiler", lxx::utf8( module ), lxx::utf8( source ), lxx::utf8( output ) } ); } );
}

static void lxxLinkError( lpp::LppLinkErrorHookId, const wchar_t* const module, const wchar_t* const output )
{
	lxx::onEvent( [&]( lxx::Global& g ) { g.status.errors.push_back( { "linker", lxx::utf8( module ), {}, lxx::utf8( output ) } ); } );
}

static void lxxPostPatch( lpp::LppHotReloadPostpatchHookId, const wchar_t* const module, const wchar_t* const* const files, unsigned int fileCount, const wchar_t* const* const, unsigned int )
{
	lxx::onEvent( [&]( lxx::Global& g ) {
		lxx::addUnique( g.status.modules, lxx::utf8( module ) );
		for( unsigned int i = 0; i < fileCount; ++i )
			lxx::addUnique( g.status.files, lxx::utf8( files[i] ) );
	} );
}

LPP_GLOBAL_HOTRELOAD_START_HOOK( lxxGlobalStart );
LPP_GLOBAL_HOTRELOAD_END_HOOK( lxxGlobalEnd );
LPP_COMPILE_START_HOOK( lxxCompileStart );
LPP_COMPILE_ERROR_HOOK( lxxCompileError );
LPP_LINK_ERROR_HOOK( lxxLinkError );
LPP_HOTRELOAD_POSTPATCH_HOOK( lxxPostPatch );

#endif
