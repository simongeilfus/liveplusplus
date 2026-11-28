# liveplusplus

[Molecular Matters's Live++](https://liveplusplus.tech/) is really easy to use already but this small wrapper makes it a little bit easier. CMake downloads the Live++ SDK (2.11.5, hash checked) on the first configure, and the `liveplusplus` target carries everything a Live++ build needs, so linking it is the whole integration.

## Linking

```cmake
add_subdirectory(liveplusplus)
target_link_libraries(MyApp PRIVATE liveplusplus)
```

The target's interface carries, in the configurations Live++ is enabled for:

- the defines `LPP_ENABLED` and `LPP_PATH` (the SDK folder);
- `/Zi` and the link flags Live++ requires (`/FUNCTIONPADMIN /OPT:NOREF /OPT:NOICF /DEBUG:FULL`);
- `lxx/autoinit.h` forced into every C++ translation unit (`/FI`), which starts a default agent during static initialization.

In the other configurations it adds nothing but the include path, and the library compiles to stubs (`lxx::status()` reports `off`).

`LXX_CONFIGS` (a cache list such as `DebugLxx;ReleaseLxx`) names the configurations that enable Live++; empty enables every configuration. The target property `LXX_ENABLED` holds that condition as a generator expression (1 or 0 per configuration), for consumers that record whether a build carries Live++.

A static library linking `liveplusplus` PUBLIC passes all of this to the executables that link it.

## No code needed

With auto-init the app needs no Live++ code at all: the default agent starts before `main`, enables the executable and its import modules, and connects to the Live++ Broker (starting it when none runs). Hot-reload with the Broker's shortcut (ctrl + alt + F11 by default) or `lxx::scheduleReload()`.

- Project preferences: the agent reads the `.json` file the `LXX_PREFERENCES` environment variable names, else `lxx_preferences.json` next to the executable when present.
- Opt out: `LXX_AUTOINIT=0` in the environment skips it at run time; define `LXX_NO_AUTOINIT` on a target, or configure with `-DLXX_AUTOINIT=OFF`, to compile it out.

## Creating the agent yourself

`lxx::initDefaultAgent` and `lxx::initSynchronizedAgent` create the agent once and return the existing one afterwards, so code written for earlier versions of this wrapper keeps working with auto-init on (later preferences are ignored then: use `lxx_preferences.json`). Asking for a synchronized agent while auto-init created a default one throws: define `LXX_NO_AUTOINIT` on that target.

```cpp
#include "lxx/lxx.h"

void init()
{
#if defined( LPP_ENABLED )
	lxx::initSynchronizedAgent();
#endif
}

void update()
{
#if defined( LPP_ENABLED )
	if( lxx::wantsReload() )
		lxx::reload();
#endif
}
```

A path to a previously created .json file, or a preferences struct, can be given at creation:

```cpp
lpp::LppProjectPreferences preferences = lpp::LppCreateDefaultProjectPreferences();
preferences.exceptionHandler.isEnabled = true;
lxx::initDefaultAgent( &preferences );
```

## Status and reload API

The wrapper registers Live++'s global hooks (hot-reload start and end, compile start and error, link error, post-patch) and keeps a thread-safe status:

```cpp
const uint64_t before = lxx::scheduleReload();                 // throws without an agent
if( auto s = lxx::waitForOutcome( before, std::chrono::seconds( 60 ) ) ) {
	if( s->state == lxx::State::Patched ) { /* s->modules, s->files */ }
	if( s->state == lxx::State::Failed ) { /* s->errors: compiler or linker output verbatim */ }
}
lxx::Status now = lxx::status();                                // agent, connection, state, last reload
```

- `lxx::isInitialized()`, `lxx::agentKind()` (`None`, `Default`, `Synchronized`).
- `Status::state`: `Off`, `Idle`, `Compiling`, `Patched`, `Unchanged` (nothing to recompile) or `Failed`; `Status::connection`: `none`, `pending`, `connected`, `failed`, `unexpected version blob`, `version mismatch` (the agent's connection callback).
- A reload with compile or link errors counts as finished once the hooks stay silent for 2 s.
- With a synchronized agent, a scheduled reload applies at the app's next `lxx::reload()`.

## Licence

Live++ needs an active licence on the machine. An expired licence only shows when a reload is scheduled: the Broker opens a licence dialog and nothing compiles, so `waitForOutcome` times out. Activate or renew with `third_party/LivePP/CLI/LPP_License_x64_CPP.exe --activate` (see its `-h`) or the Broker's Licensing > Activate.
