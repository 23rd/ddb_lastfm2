# Last.fm Scrobbler 2 for DeaDBeeF

This plugin updates Now Playing and scrobbles tracks to Last.fm. It skips
pauses and seeks when counting listening time, saves unsent scrobbles
locally and retries them when the connection returns.

With the DeaDBeeF headers in `../deadbeef/include`, run
`cmake -S . -B build && cmake --build build`. Copy the built module to
DeaDBeeF's plugins folder and restart the player. Disable the built-in
scrobbler, enter your [Last.fm API key and shared secret](https://www.last.fm/api/accounts)
in **Last.fm Scrobbler 2** settings and enable scrobbling. Choose
**Last.fm > Connect in browser** to authorize your account.
