# Music from Music Assistant (Sendspin)

How a panel plays music from [Music Assistant](https://www.music-assistant.io/): on a board with a
speaker and the player (the JC3248W535, the JC4880P443C; `CONFIG_HC_SENDSPIN`). The panel is a
Sendspin player, Music Assistant's own protocol for music in step across rooms: Music Assistant
finds it on the network, plays on it alone or together with its other speakers, and the panel's
Player page shows what plays and controls it (docs/architecture.md section 9.6, Sendspin).

Music Assistant 2.10.7 or newer (it speaks Sendspin 1.0; tested with 2.10.8). Music Assistant's
own Home Assistant integration then shows the panel as a media player; the panel itself adds no
entity to Home Assistant.

## 1. Switch it on

Off by default. On the panel: Settings → Sound → "Music Assistant" → **Sendspin** on. Or in the web
UI: Player → card "Music Assistant" → **Sendspin: play from Music Assistant**. The panel then
announces itself on the network (mDNS `_sendspin._tcp`, port 8928) under its name, `hassctrl-7e7d`
(top of its web UI). Music Assistant needs to reach the panel on TCP port 8928.

## 2. Pair

Every connection is encrypted. Music Assistant lists the panel under Settings → Players with
"Setup required" until it is paired:

1. In Music Assistant: the panel's player → set up / pair.
2. The panel shows a 6-digit code at the top of the screen ("Pair with Music Assistant ...",
   the screen wakes for it; in Settings the Sound page shows it).
3. Type the code in Music Assistant. The code goes away, Settings → Sound says the server's name.

The pairing stays on the panel (its NVS) through restarts and updates; a backup file does not carry
it. **Allow unpaired** (Settings → Sound, the web card) lets any Music Assistant on the network play
without pairing. **Forget pairings** makes every Music Assistant pair again.

## 3. Play

Play on the panel's player in Music Assistant, alone or in a group with other speakers. On the
panel: Settings → the play symbol of the status bar opens the Player page with the track, its cover
and the group; its buttons (play/pause, previous, next, stop, seek, shuffle, repeat) control Music
Assistant. **Switch group** moves the panel to the next group that plays (then back to its own).

* One volume: Music Assistant's volume of the panel is the panel's volume, and a change on the
  panel shows in Music Assistant. Music Assistant's mute shows as "Muted" on the Player page;
  moving the volume ends it.
* The last one wins: music started on the panel (a media tile, the SD card) takes over and the
  panel leaves its group, which plays on in the other rooms; music from Music Assistant stops the
  panel's own.
* An alarm or a sound of `hassctrl_say` ([say.md](say.md)) plays over the music; the panel misses
  that part and goes on in step with the others.
* An update of the panel takes it out of its group.
* **Delay**: Music Assistant's player settings have a delay (0 to 5000 ms) for a speaker that
  sounds late or early against the others; the panel shows it on Settings → Sound.

## 4. When it does not work

| What | Why |
| --- | --- |
| Music Assistant does not list the panel | Sendspin is off, or mDNS does not reach Music Assistant (another network, a Docker network without host mode): add the panel's address under the Sendspin provider's manual discovery |
| "Setup required" in Music Assistant, "Not paired" on the panel | Music Assistant connected without pairing and Allow unpaired is off: pair (section 2) or switch it on |
| The code never shows | the panel's Sendspin is off, or Music Assistant is older than 2.10.7 (Sendspin before 1.0) |
| Switch group joins a group, nothing plays | Music Assistant 2.10.8 in a group whose first speaker left it by Switch group: start the music again in Music Assistant (a new group plays) |
| Sound stops for a moment and comes back | the Wi-Fi dropped audio; the console `sendspin` shows the clock's error and the frames played |

Console (development boards): `sendspin` shows the state, the server, the group, the stream, the
clock's error and what was played; `sendspin on|off`, `unpaired on|off`, `forget`, `play`, `pause`,
`next`, `prev`, `switch`, `seek <s>`.
