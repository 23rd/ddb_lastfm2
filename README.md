# Last.fm Scrobbler 2 for DeaDBeeF

A standalone DeaDBeeF plugin by 23rd. It uses Last.fm API 2.0 for browser
authorization, Now Playing and scrobbling. Each Last.fm account has its own
pending plays in a local SQLite database. No API credentials ship with the plugin.

## Build and test

Use CMake 3.18 or newer, C++17, DeaDBeeF headers for plugin API 1.18 or newer,
libcurl, SQLite 3 and libxml2. The macOS SDK supplies these libraries. Linux
also needs pkg-config and GIO. The Windows adapter targets MinGW-w64.

With the DeaDBeeF source tree alongside this repository, run

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

For a different SDK location, pass `-DDEADBEEF_INCLUDE_DIR=/path/to/deadbeef/include`
to CMake. For a universal macOS build, add `-DCMAKE_OSX_ARCHITECTURES='arm64;x86_64'`
during configuration. Non-Xcode macOS builds use ad-hoc signing for local
testing. Pass `-DDDB_ADHOC_SIGN=OFF` to manage signing separately.

The tests use synthetic accounts and responses. The Unix integration test opens
the built module, injects playback events through the plugin ABI and stops
requests before transport. No Last.fm account or running player is required.

## Install

Quit DeaDBeeF before installing or replacing a module. On macOS run

```sh
cmake --install build --prefix "$HOME/Library/Application Support/Deadbeef/Plugins"
```

On Linux use `$HOME/.local/lib/deadbeef` as the prefix. On Windows put
`ddb_lastfm2.dll` and its runtime dependencies in the player's plugin search path.
Keep the module filename unchanged so DeaDBeeF can find its load function.

## Connect

1. Start DeaDBeeF and open Preferences → Plugins → Last.fm Scrobbler 2.
2. Enter the API key and matching shared secret for your [Last.fm application](https://www.last.fm/api/accounts).
   Apply the settings. The plugin never asks for your Last.fm password.
3. Choose **Last.fm → Connect in browser** from the main menu. Approve access
   on Last.fm within five minutes. The plugin checks for approval automatically.
4. Choose **Last.fm → Show status** to verify the username. If the browser does
   not open, check the status and the DeaDBeeF log.
5. Disable the built-in **last.fm scrobbler**, then enable **Enable scrobbling**
   in this plugin. Start a new track. While the built-in scrobbler is enabled,
   this plugin pauses collection and delivery to avoid duplicate submissions.

Credentials and the user session use DeaDBeeF's `.secret.` settings. Treat the
player's secrets file as sensitive plaintext. **Disconnect** clears the local
session and preserves pending plays. Remove the application in
[Connected Applications](https://www.last.fm/settings/applications) to revoke
access on Last.fm. Changing the API key or secret requires connecting again.

## Track selection

Blank format fields read the original artist, title, album and album artist
tags separately. Override any field with a DeaDBeeF title formatting expression.
For example, use `$if2(%album artist%,%artist%)` for the artist field if you
prefer the album credit. **Skip if format returns text** excludes a track from
both Now Playing and submission whenever the expression returns any text,
including a literal zero. For example, `$if($stricmp(%genre%,Podcast),skip,)`
excludes the Podcast genre. The MusicBrainz recording ID is optional.

Artist and title must be present. The plugin captures the formatted tags when
the track starts. A new play picks up changes to tag formats and exclusions.

## Playback timing

**Now Playing delay (seconds)** defaults to 5 and accepts 0–30. Even at zero
the plugin waits for playback to advance. It checks the player's position locally
every half second while needed. Pausing stops the clock and cancels any pending
Now Playing update. Resuming continues the clock. A play already announced to
Last.fm is not announced again on every resume. Last.fm may continue showing a
previously received status until it expires.

A track longer than 30 seconds qualifies after half its duration or four minutes,
whichever comes first. The plugin records it in SQLite as soon as the local
counter reaches the threshold. The counter ignores seek jumps, stalls, pauses
and long gaps between samples. If it undercounts, the plugin checks DeaDBeeF's
final playback time at track change or stop. A play already queued is skipped
at that point, even if its row has been acknowledged and removed. An unknown
duration allows Now Playing only.

## Request limits

- The worker starts at most one API request per second across all methods.
  Now Playing updates are at least five seconds apart. Only the latest pending
  update is retained, and changing tracks cancels it.
- HTTP 429 or Last.fm error 29 pauses the whole worker for at least one minute.
  Consecutive limits double this pause up to one hour. The macOS build also
  honors longer Retry-After values through libcurl. The deadline survives a
  restart and manual retry. New qualifying plays stay in the queue.
- **Last.fm → Show status** reports requests since launch by type, the pending
  count and any API cooldown. Viewing status makes no network requests.
  These limits apply to this plugin instance. Other clients can share the
  application's or network's allowance.

## Delivery and troubleshooting

- The queue lives in `ddb_lastfm2/queue.sqlite3` inside DeaDBeeF's state
  directory. On macOS this is under `~/Library/Application Support/Deadbeef/State`.
  Pending rows contain the account name, track metadata and original start time.
- The worker sends up to 50 tracks in chronological order. It retries temporary
  failures after five seconds and doubles the delay up to 15 minutes.
  **Last.fm → Retry pending scrobbles** requests an immediate attempt.
- Accepted plays and permanent per-track rejections (codes 1–3) leave the
  queue. Future timestamps, daily limits and unknown ignore codes stay queued.
  **Show status** displays the pending count and latest result. The player log
  records error codes. Error 9 requires reconnecting to the same account.
- Duplicate events with the same account, timestamp, artist and title are
  collapsed while pending. If Last.fm accepts a request but its reply is lost,
  a retry can resubmit the same play.
