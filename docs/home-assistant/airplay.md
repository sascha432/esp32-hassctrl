# Music from an iPhone, iPad or Mac (AirPlay)

How a panel plays what an Apple device sends over AirPlay: on a board with a speaker and the player
(the JC3248W535, the JC4880P443C; `CONFIG_HC_AIRPLAY`). The panel is an AirPlay 1 receiver (RAOP):
it shows up in the AirPlay list of an iPhone, iPad or Mac (the Music app, Control Center, any app
that plays over AirPlay, iTunes), plays the music on its speaker, and its Player page shows what
plays (docs/architecture.md section 9.6, AirPlay).

It needs nothing from Home Assistant. Not AirPlay 2: the panel cannot join a group of AirPlay 2
speakers from an iPhone, and the Home app does not list it (docs/architecture.md: why).

## 1. Switch it on

Off by default. On the panel: Settings → Sound → "AirPlay" → **AirPlay** on. Or in the web UI:
Player → card "AirPlay" → **AirPlay: play from an iPhone, iPad or Mac**. The panel then announces
itself on the network (mDNS `_raop._tcp`, port 5000) under its name, `hassctrl-7e7d` (top of its
web UI). The sender needs to reach the panel on TCP port 5000 and on the UDP ports a session opens;
the panel asks the sender for its clock on the sender's UDP port.

## 2. Play

On the iPhone: Control Center → the AirPlay symbol of the music → the panel. On a Mac: the AirPlay
menu of the Music app or the sound output. No pairing and no code.

* The music starts about 2 s after the sender sent it (AirPlay 1's fixed delay), in step with the
  sender's clock: a video on the sender stays in step with the sound.
* The panel has one speaker: the stereo music plays mixed to mono.
* One sender at a time: a second one that picks the panel takes over, the first loses it.
* The Player page (Settings → the play symbol of the status bar) shows the track, its cover and
  the chip "AirPlay"; its play/pause, previous, next and stop go to the sender (its remote control,
  DACP, which iTunes and the Music app offer). Without one (some apps) the buttons do nothing:
  control the music on the sender. AirPlay has no seek, shuffle or repeat on the receiver.
* One volume: the sender's volume of the panel is the panel's volume (its slider from the bottom to
  the top is 0 to 100 %), and a change on the panel goes to the sender when it has a remote
  control. The sender's mute keeps the panel silent until it unmutes.
* The last one wins: music started on the panel (a media tile, the SD card) or from Music Assistant
  takes over; the sender is asked to pause, or loses the panel when it cannot be asked. AirPlay's
  music stops the panel's own and Music Assistant's.
* An alarm or a sound of `hassctrl_say` ([say.md](say.md)) plays over the music; the panel misses
  that part and goes on in step.
* An update of the panel ends the session (the sender is asked to pause first).

## 3. When it does not work

| What | Why |
| --- | --- |
| The panel is not in the AirPlay list | AirPlay is off, or mDNS does not reach the sender (another network or VLAN, a guest network that isolates its devices) |
| It is in the list, nothing plays | the sender cannot reach the panel's ports (a firewall between them); the console `airplay` shows whether packets come |
| The Player page's buttons do nothing | the sender has no remote control (Settings → Sound → AirPlay says so): control the music on the sender |
| The music stops when the panel's own music starts | the last one wins (section 2) |
| An iPhone wants AirPlay 2 features (a group with HomePods, the Home app) | the panel speaks AirPlay 1 only |

Console (development boards): `airplay` shows the state, the sender, the stream, the clock's round
trip and the playout's error, the packets (asked again, recovered, lost, late) and the audio;
`airplay on|off`, `leave`, `play`, `pause`, `toggle`, `next`, `prev`, `stop`.

## Where the code comes from

The receiver is this project's own C++ (`components/airplay`), ported from the AirPlay 1 receiver
of [squeezelite-esp32](https://github.com/sle118/squeezelite-esp32) (`components/raop`; its RTP part after HairTunes). The RSA key every AirPlay 1 receiver holds is the AirPort Express's, published long ago
and part of every such receiver. The ALAC decoder is Espressif's `esp_audio_codec` (section 9.6,
MP3). AirPlay is a trademark of Apple Inc.; this project is not affiliated with Apple.
