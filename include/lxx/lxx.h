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
#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#if ! defined( LPP_PATH )
	#define LPP_PATH "OVERRIDE_IF_NOT_USING_CMAKE"
#endif

namespace lpp {
struct LppDefaultAgent;
struct LppSynchronizedAgent;
struct LppProjectPreferences;
}

namespace lxx {

//! The agent the process holds: none, a default agent (reloads apply on Live++'s own schedule) or a synchronized one (reloads apply when the app calls reload).
enum class AgentKind { None, Default, Synchronized };

//! Where hot reload stands: Off without an agent (or in a build without Live++), Idle before the first reload, Compiling during one, then the outcome of the last one: Patched, Unchanged (nothing to recompile) or Failed.
enum class State { Off, Idle, Compiling, Patched, Unchanged, Failed };

//! A compiler or linker failure of the last reload, with the tool's output verbatim.
struct Error {
	std::string kind;    // "compiler" or "linker"
	std::string module;  // the module being recompiled
	std::string file;    // the source file, empty for a linker error
	std::string output;
};

//! A snapshot of the hot reload state; the lists describe the last reload (or the one in flight while Compiling).
struct Status {
	State                    state = State::Off;
	AgentKind                agent = AgentKind::None;
	bool                     autoInitialized = false;
	std::string              connection = "none";  // none, pending, connected, failed, unexpected version blob, version mismatch
	std::string              version;              // the Live++ API version built against, empty in a build without Live++
	uint64_t                 scheduled = 0;        // scheduleReload calls so far
	uint64_t                 outcomes = 0;         // reloads finished so far (Patched, Unchanged or Failed)
	std::vector<std::string> modules;              // modules patched
	std::vector<std::string> files;                // modified files the patch carries
	std::vector<std::string> compiled;             // sources compiled
	std::vector<Error>       errors;
	double                   seconds = 0.0;        // duration of the last reload
};

//! The lowercase name of a state (off, idle, compiling, patched, unchanged, failed).
const char* toString( State state );
//! The lowercase name of an agent kind (none, default, synchronized).
const char* toString( AgentKind kind );

//! Creates the default agent with optional project preferences, or returns the existing one; replaces an auto-initialized agent of the other kind and throws when the app created that one itself.
lpp::LppDefaultAgent& initDefaultAgent( const lpp::LppProjectPreferences* projectPreferences = nullptr, const std::filesystem::path& lppPath = LPP_PATH );
//! Creates the default agent with project preferences read from a .json file, or returns the existing one, as above.
lpp::LppDefaultAgent& initDefaultAgent( const std::filesystem::path& projectPreferencesPath, const std::filesystem::path& lppPath = LPP_PATH );
//! Creates the synchronized agent with optional project preferences, or returns the existing one, as above.
lpp::LppSynchronizedAgent& initSynchronizedAgent( const lpp::LppProjectPreferences* projectPreferences = nullptr, const std::filesystem::path& lppPath = LPP_PATH );
//! Creates the synchronized agent with project preferences read from a .json file, or returns the existing one, as above.
lpp::LppSynchronizedAgent& initSynchronizedAgent( const std::filesystem::path& projectPreferencesPath, const std::filesystem::path& lppPath = LPP_PATH );

//! True once an agent exists.
bool isInitialized();
//! The kind of agent the process holds.
AgentKind agentKind();

//! The default agent; throws unless one exists.
lpp::LppDefaultAgent& defaultAgent();
//! The synchronized agent; throws unless one exists.
lpp::LppSynchronizedAgent& synchronizedAgent();

//! Synchronized agent: true when Live++ wants to hot-reload, optionally synchronizing with compilation as well.
bool wantsReload( bool synchronizeWithCompilation = false );
//! Synchronized agent: applies the pending hot-reload, waiting until the changes are applied by default.
void reload( bool waitUntilChangesAreApplied = true );
//! Synchronized agent: true when Live++ wants to hot-restart the process.
bool wantsRestart();
//! Synchronized agent: hot-restarts the process now; does not return.
void restart();

//! Schedules a hot-reload of every modified file and returns the outcome count to pass to waitForOutcome; throws without an agent. A synchronized agent applies it at the app's next reload call.
uint64_t scheduleReload();
//! The current hot reload state; thread-safe; a reload whose compile failed counts as finished once Live++ reports nothing more for a moment.
Status status();
//! Waits until more than \a outcomes reloads finished and returns the status then, or nullopt after \a timeout; a reload whose compile failed counts as finished once Live++ reports nothing more for a moment.
std::optional<Status> waitForOutcome( uint64_t outcomes, std::chrono::milliseconds timeout );

//! What lxx/autoinit.h calls at static initialization: creates a default agent unless LXX_AUTOINIT is 0 in the environment, with the project preferences file LXX_PREFERENCES names, else lxx_preferences.json next to the executable when present; never throws, returns whether an agent exists.
bool autoInit() noexcept;

}
