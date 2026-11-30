# Web app

The setup, login, Status, Home Assistant, Wi-Fi, Hotspot, Camera, Player, Dashboard, Logs and System
pages in `web/`. The look, the page frame and how a page is built:
[web-design.md](web-design.md). The dashboard editor: [web-dashboard-editor.md](web-dashboard-editor.md).
The built-in recovery page and the recovery app: [web-recovery.md](web-recovery.md).

## 1. Site map

```
Setup                     only while the device is not set up, no login
  Wi-Fi  ->  Web UI login  ->  Done
Login
Main pages                after login
  Status                  device, Wi-Fi, hotspot, Home Assistant, memory, uptime
  Home Assistant          URL, token, test connection
  Wi-Fi                   saved networks (up to 5), add, forget, reconnect
  Hotspot                 on or off, name, password, new password
  Camera                  only with a camera: the web stream (on, size, frame rate, quality,
                          login) and its addresses
  Player                  only with the media player: what plays, play/pause, previous, next,
                          stop, seek, shuffle, repeat, volume, the songs that come next
  Dashboard               areas and tiles editor, YAML import (with includes) and export,
                          validation errors
  Time                    the clock, time zone (Home Assistant's or fixed), two SNTP servers
  Logs                    view and filter, debug mode
  SD card                 only with a card slot: files, upload, rename/move, download from a
                          URL, format
  System                  backup (export and import), firmware and file system update,
                          restart, factory reset
Recovery                  compiled into the firmware: login, update, format
```

The dashboard is edited here. YAML import and export are for advanced users, also
with a tool. The SD card page is the web UI's file manager, for the card (the screen has one too,
Settings, System, SD card); the device's own file system has none.
Settings are exported and imported on the System page as YAML, without secrets; an import may
carry passwords added by hand.

## 2. Setup pages

The captive portal opens the first page. Three steps, shown as `1 / 3` in the header.

```
+--------------------------------------------+
| Set up hassctrl-1a2b                 1 / 3 |
+--------------------------------------------+
| Choose your Wi-Fi                 [rescan] |
| +--------------------------------------+   |
| | Home-Net             [lock]  ||||    |   |
| | Neighbor             [lock]  |||     |   |
| | Guest                        ||      |   |
| | Other network ...                    |   |
| +--------------------------------------+   |
| Password                                   |
| [************************]          [show] |
|                              [  Connect  ] |
+--------------------------------------------+
```

The web UI login page follows, with the same fields as on the screen. The last page shows where
the device is now reachable:

```
+--------------------------------------------+
| Set up hassctrl-1a2b                 3 / 3 |
+--------------------------------------------+
| Connected to Home-Net                      |
|                                            |
| Join Home-Net with this phone and open     |
|   http://hassctrl-1a2b.local               |
|   http://192.168.1.57                      |
|                                            |
| [ ] Keep the hotspot on                    |
|                                 [  Done  ] |
+--------------------------------------------+
```

When the device joins the home network, the phone may lose the hotspot for a moment
(accepted). The page follows the state on the live socket (section 4.3), which comes back by
itself, and shows the result as soon as the phone is back. The hotspot
stays on for 15 minutes after the setup with the same password, so there is no hurry.

If the screen and a phone submit setup data at the same time, the first submission wins and the
other side is not told.

## 3. Login

```
+--------------------------------------------+
| hassctrl-1a2b                              |
+--------------------------------------------+
|                                            |
|   Username  [admin                  ]      |
|   Password  [************           ]      |
|   [x] Remember me                          |
|                             [  Log in  ]   |
+--------------------------------------------+
```

* **Remember me** stores a persistent cookie that lasts 90 days. Without it the
  cookie ends with the browser session.
* The cookie is a signed token holding the username and the expiry, so no session table is
  needed.
* **Anything that changes ends all tokens**: the username, the password, or a counter
  stored in NVS. The counter is increased by "Log out everywhere" on the System page (Password card).
* **Change the password**: System, card "Password": the current password, the new one
  twice (8 to 64 characters). `POST /api/password` (`current`, `password`, the login of the
  session): a wrong current password waits 1 s and answers 400 (not 401, which would send the web
  UI to its login page). Every other session ends; the browser that changed it gets a new session
  cookie, not remembered. The username stays (a new one: the reset on the screen or a `webui:` file).
* **From a file**: a `webui:` section with `user` and `password` in the backup file or
  in a dashboard import's `hass.yaml` replaces the login (same rules as the setup page; every
  session ends, the browser that imported signs in again). Import only: the device stores a
  hash, the export writes a commented hint where the section goes.
* How: the signing key is derived from the stored login record and the counter,
  `key = HMAC(stored password hash, counter)`. The stored hash is `hash(salt, username,
  password)` with PBKDF2. A new password or username gives a new hash, a new counter gives a new
  key, and either way every old token fails the check. The counter is kept out of the password
  hash itself, because the device stores only the hash: increasing a counter inside it would
  need the plain password. So "log out everywhere" works without asking for the password.
* Failed logins are slowed down (1 s). Log out is at the bottom of the menu.
* PBKDF2-HMAC-SHA256 with 1000 iterations: 10000 took 5.3 s on the ESP32 (PSA crypto) and
  blocked the web server for every login; 1000 take about 0.4 s.

## 4. Main pages

**Home Assistant.** URLs found by mDNS are offered in the list, a URL can also be typed. The token
field is empty. `stored` says that a token exists.

Code: `components/hass`, `api_hass.cpp`, the `ha` view of `web/app.js`.

* The connection card shows the state (not set up, waiting for Wi-Fi, connecting, connected,
  token rejected, disconnected with the seconds to the next try), the problem in words, the
  address, Home Assistant's version and how long it is connected. It follows the connection live
(section 4.3, checked every 2 s). "Try
  now" after a rejected token or while disconnected.
* `Search` asks the network for `_home-assistant._tcp` (mDNS, 2 s; it runs by itself while no
  address is set). Home Assistant announces its own address (`internal_url`), its name and its
  version; a tap takes the address.
* The address is cleaned up: `http://` is added, `ws://`/`wss://` become `http://`/`https://`,
  a path (`/lovelace/0`) is dropped, the port is checked. The token is checked for characters a
  token cannot have (a space from pasting).
* **Save and connect** with a new token asks Home Assistant first (`GET /api/` with the token,
  up to 10 s). If it rejects the token (HTTP 401) nothing is stored, the stored token stays
  and the error shows. Otherwise, also without an answer, both are stored and the connection
  starts; the status shows the result within seconds. An empty token field keeps the stored
  token without a test.
* The header's `HA` is green while connected, red for a rejected token, yellow otherwise.
* A self-signed certificate (https): when the bundle does not trust the server's
  certificate, the card "Certificate not trusted" shows its SHA-256 fingerprint
  (`AB:CD:...`, as browsers show it) and asks to compare it with the browser's. **Trust this
  certificate** stores it and connects. From then on the card "Certificate" shows the trusted
  fingerprint with **Forget**. A new address forgets it. If the server presents a different
  certificate later, the problem reads "the server's certificate changed" and the new
  fingerprint is offered.
* A board with a motion sensor: the row "Motion helper" with `input_boolean.<device>_motion`, and
  "missing" when Home Assistant has no such entity ([motion-sensor.md](../../home-assistant/motion-sensor.md) section 4).
* API: `GET /api/hass` (also `certificate` and `refused_certificate`, SHA-256 as hex, empty:
  none; `motion_helper`: empty without a sensor, `unknown`, `missing`, `found`, and `motion_entity`), `POST /api/hass` (`url`, `token`; a new token is tried first, 400 when Home Assistant
  rejects it; an empty token keeps the stored one, an empty url removes both), `POST /api/hass/reconnect`, `POST /api/hass/certificate` (`fingerprint`, 64 hex
  digits, colons allowed; empty forgets it), `GET /api/hass/discover`, and for the
  dashboard editor's entity picker `GET /api/hass/entities`, `GET /api/hass/entity`, its media folder picker `GET /api/hass/media`
  ([web-dashboard-editor.md](web-dashboard-editor.md) section 3). The token is write-only. The recovery app has none of them (404).

```
+--------------------------------------------+
| hassctrl-1a2b            [Wi-Fi] [HA]  [=] |
+--------------------------------------------+
| Home Assistant                             |
|  Status  Not connected: invalid token      |
| +--------------------------------------+   |
| | URL                                  |   |
| | [http://homeassistant.local:8123  v] |   |
| | Token                        stored  |   |
| | [paste a new token                 ] |   |
| | [ Search ]        [ Save and connect ]|   |
| +--------------------------------------+   |
| Create a token in Home Assistant:          |
| Profile > Security > Long-lived tokens     |
+--------------------------------------------+
```

**Time.** The card "Clock" (the local time or "not set", the time zone in use with "fixed" or
"Home Assistant's", the POSIX rule in use, how long ago a server last answered; live, checked every second) and the form
"Settings": the time zone ("From Home Assistant" first, with Home Assistant's zone, the default;
then the IANA names of the firmware grouped by region; last "Custom rule (POSIX TZ)", a text
field for a rule such as `CET-1CEST,M3.5.0,M10.5.0/3`, for a zone or a change the list does not
have yet, filled with the rule in use and checked with `core::parse_tz_rule`; "This browser's"
when the browser's zone is in the list) and time server 1 and 2 (a host name or an address of up to 63 characters, the
defaults `pool.ntp.org` and `time.cloudflare.com` as placeholders: both empty uses them, one empty
is not asked); Save. A fixed zone stays when Home Assistant sends its own; "From Home Assistant"
takes Home Assistant's again (UTC until it first answered). New servers restart SNTP, which asks
at once when the Wi-Fi is up; the clock keeps its time until one answers. Written at once and kept
in NVS (`time/fixed`, `time/server1`, `time/server2`; Home Assistant's zone in `time/zone`).
Code: `components/platform` (`time_sync.cpp`), `api_time.cpp` (`Config::time`, set by main).
API: `GET /api/time` (`synced`, `now`, `local`, `zone` in use, `rule`, `fixed_zone`, `hass_zone`,
`last_sync`, `servers`, `defaults`), `POST /api/time` (any of `fixed_zone`, a name or a rule, empty for
Home Assistant's, `server1`, `server2`; a zone the firmware does not know or a bad name is a 400 and
nothing changes), `GET /api/time/zones` (the names, sorted). Backup section `time` (`zone`, the
fixed name or rule or empty, `server_1`, `server_2`). Not in the recovery app (404); its Time page says so.

**Logs.** Viewable over the web with a filter and a debug mode. No live view: the page shows the
log as of loading, `Refresh` loads it again.

Code: `components/logbuf`, `api_log.cpp`. The last 16 KB of esp_log messages in
PSRAM, the oldest lines go first, empty after a restart. Errors and warnings are always kept,
Debug (stored) keeps info messages as well (ESP-IDF has no "notice"). The console's `log` level
only changes the serial output. Filter: Errors, Warnings and errors, Everything (the default).
Times are the device's clock once it is set, else `+h:mm:ss` since the start. Download saves the
whole log as text. The bar right of the box drags the page wider than its 800 px,
kept in the browser, a double-click goes back to the default. API: `GET /api/log` `{"debug", "capacity"}`, `POST /api/log` `debug=1|0`,
`GET /api/log.txt` one line per message, `<unix time or 0> <esp_log line>`.

```
+--------------------------------------------+
| hassctrl-1a2b            [Wi-Fi] [HA]  [=] |
+--------------------------------------------+
| Logs                         [Errors   v]  |
| +--------------------------------------+   |
| | 12:41:07 E wifi  wrong password      |   |
| | 12:41:12 I wifi  retry in 10 s       |   |
| | 12:41:22 I wifi  connected           |   |
| +--------------------------------------+   |
| [ Refresh ]  [ Download ]   Debug  [  o]   |
+--------------------------------------------+
```

**SD card** (in the menu only when `/api/status` has `"sd"`, a firmware with `CONFIG_HC_SDCARD`;
the Status page has a line "SD card" then; the web image of a firmware without the option has no
such page, `tools/build_web.py`). Code: `components/sdcard`, `api_sd.cpp`, the `sd` view of
`web/app.js`. Cards:

* **Card**: the space ("31.1 of 31.1 GB free", MB below 1 GB) or the state (no card, not
  formatted), the card's name and clock. The slot has no card detection: a card is put in or
  taken out with the device off, it is mounted when the device starts.
* **Files**: the folders of the card with a path to click back, a file is a download link, a
  folder opens; Rename (a prompt with the path on the card: another folder in front moves it
  there, never over a name that exists), Delete for a file or an empty folder (a question first),
  New folder, Upload into
  the folder shown (several files, a progress bar). An upload goes to `<name>.part` and replaces a
  file of the name only when it is complete. Alarm sounds are MP3 files in `sounds/alarms`,
  saved recordings are in `recordings`.
* **Download from a URL**: an `http://` or `https://` address (the IDF certificate bundle, up to 5
  redirects) and a file name in the folder shown (empty: the URL's last part); the device
  downloads it in the background, the card shows the progress (live), one download at a time.
* **Format**: the login's password again and a question; erases the card and writes one FAT over
  all of it. A wrong password waits a second and is answered 400 (the session stays). In setup
  mode (no login) confirm alone.

API, login required: `GET /api/sd` (state, `total_kb`, `free_kb`, name, `clock_khz`, `fetch`
{state, path, done, total, error}), `GET /api/sd/list?dir=` (entries: name, size, dir),
`GET /api/sd/file?path=` (the file), `POST /api/sd/file?path=` (the body is the file),
`POST /api/sd/delete` and `/api/sd/mkdir` (`path`), `POST /api/sd/rename` (`from`, `to`: 404 when
`from` is missing, 409 when `to` exists, 400 for a folder into itself), `POST /api/sd/fetch` (`url`, `path`: 202),
`POST /api/sd/format` (`confirm=yes`, `password`).
Paths are relative to the card; `..`, a backslash and control characters are refused (400).
Measured on the JC4880P443C (2026-10-23): 5 MB upload 4.2 s, download 10.9 s (the TCP send
buffer of 5760 bytes limits it), format of 32 GB 2.5 s. A file's download and upload run on a task
of their own (section 4.3): the other pages keep answering meanwhile. While one runs, Format
answers 409 ("a file on the card is being sent or received"): the card is not taken from
under the transfer.

**System.** The Device card shows the firmware version and its build time (`device.built` of
`/api/status`, "2026-10-27 12:34", the building machine's local time), uptime and free memory.
Firmware and file system updates are uploaded here, see section 5. The
backup card sits above the update card, so the backup is seen before an update.

Backup: one YAML file with the sections `network`, `display`, `sound`, `alarm`,
`camera`, `hass`, `time`, `webui` (import only, section 3) and the dashboard (`defaults`, `tiles`); Export all, Settings only,
Dashboard only (`GET /api/backup.yaml[?parts=settings|dashboard]`). A section of something the
device does not have (`sound`, `alarm`, `camera`) is not written, and in a file from another
device it is ignored ("camera (not on this device)"). No password and no token is written; a
Wi-Fi `password:`, a `hass:` `token:` or a `camera:` `stream_password:` added to the file by hand
is used. `camera:` holds `mains_hz`, `auto_exposure`, `brightness`, `exposure_us`, `gain` (in
1/16), `mirror`, `flip`, `stream`, `stream_size` (full, half), `stream_fps`, `stream_quality`,
`stream_user`; another `stream_user` without a `stream_password` drops the stored password, and
the stream stays off without a login (a note says so). A trusted self-signed
certificate is written as `hass:` `certificate:` (its SHA-256) and trusted again on import. Import and Check upload the
file (`POST /api/backup/import[?check=1]`): the whole file is checked first, one problem and
nothing changes; the answer lists the sections, the problems, what to know ("Office needs its
password") and what was ignored. A network without a password is saved as "password needed" and
not tried until it gets one. Only the main firmware: the recovery app has no backup (404), and
its System page shows no Backup card.

The dashboard import (Dashboard page, Import & export) reads the same settings sections from
`hass.yaml`: checked with the dashboard, applied after it, the message names them
("settings: hass, camera"), the notes and what was ignored. `docs/dashboard-sample/hass.yaml`
shows every section, commented out.

```
+--------------------------------------------+
| hassctrl-1a2b            [Wi-Fi] [HA]  [=] |
+--------------------------------------------+
| System                                     |
|  Firmware  0.1.0   Built  2026-10-27 12:34 |
|  Uptime  3 d 4 h                           |
|  Free memory  internal 84 KB, PSRAM 7 MB   |
| +--------------------------------------+   |
| | Backup (no passwords, no token)      |   |
| | [ Export all ] [ Settings ] [ Dash ] |   |
| | [ file ...  ]    [ Check ] [Import]  |   |
| +--------------------------------------+   |
| | Update                               |   |
| | [ Firmware ]       [ File system ]   |   |
| +--------------------------------------+   |
| | Device                               |   |
| | [ Restart ]     [ Factory reset ]    |   |
| +--------------------------------------+   |
+--------------------------------------------+
```

### 4.1 Camera stream

Only on a board with a camera (docs/architecture.md section 9.8). The stream is set on the screen
(Settings, Camera, docs/ui/lvgl/lvgl-settings.md section 3) or on the web UI's Camera page; the
picture (exposure, gain, mirror, flip, mains frequency) only on the screen, next to its preview.

**Camera page** (in the menu only when `/api/status` says `"camera": true`; not in the web image of
a board without `CONFIG_HC_BOARD_HAS_CAMERA`, `tools/build_web.py`): one form with "Stream
on", "Size" (1288 x 728 or 644 x 364), "Frames per second (at most)" 5, 10, 15 or 30, "Quality" 30 to
95 (a slider, default 50), "Username" and "Password" (the stream's own login; the password is never shown, an
empty field keeps it), Save; then the two addresses with the browser's host name. Saving with the
stream on and no complete login is refused ("the stream needs a username and a password").
Another username drops the stored password (it needs its password again), an empty username
removes the login and the stream goes off.

* `GET /api/camera` (web UI login): `{"enabled", "size": "full"|"half", "width", "height", "fps",
  "quality", "username", "password_set"}`. `POST /api/camera` with any of `enabled=1|0`,
  `size=full|half`, `fps=5|10|15|30`, `quality=30..95`, `username`, `password` (empty or missing
  keeps the stored one); answers like GET, 400 with `error` for a wrong value. 404 without a
  camera.

* `GET /api/camera.mjpg`: the MJPEG stream (`multipart/x-mixed-replace`), at most the frame rate
  of the settings, at most two at a time (a third gets 503).
* `GET /api/camera.jpg`: one picture; when no capture runs, it starts one and waits half a second
  for the exposure.
* Both answer 404 while the stream is off and ask for the stream's own login with HTTP Basic auth
  (not the web UI login), so a player or Home Assistant's MJPEG camera can open them:
  `http://user:password@<device>/api/camera.mjpg`. Plain HTTP: the login crosses the network
  readable.

### 4.2 Player

**Player page** (in the menu only when `/api/status` says `"player": true`; not in the web image of
a firmware without `CONFIG_HC_UI_PLAYER`, `tools/build_web.py`): the device's media player as its
Player page on the screen shows it (docs/ui/lvgl/lvgl-settings.md section 3, docs/architecture.md
section 9.6), both act on the same queue. The music starts on the device (a media tile, the SD
card's file manager) or comes from Music Assistant (Sendspin); the page has no browser of its own.
It follows the state on the live socket (section 4.3, checked every second).

```
+--------------------------------------------+
| Player                                     |
| +----------------------------------------+ |
| | Now playing                            | |
| | +------+  Engel                        | |
| | |cover |  Rammstein · Sehnsucht        | |
| | +------+  3 of 12                      | |
| | 1:12                              4:24 | |
| | ========o----------------------------- | |
| |       [|<]  [ > ]  [>|]  [ ■ ]         | |
| |       [Shuffle]  [Repeat all]          | |
| | Volume 50                              | |
| | ==============o----------------------- | |
| +----------------------------------------+ |
| +----------------------------------------+ |
| | Up next                                | |
| |  4. Du hast                            | |
| |  5. Bück dich                          | |
| |  ...                                   | |
| | and 2 more                             | |
| +----------------------------------------+ |
+--------------------------------------------+
```

* The cover of the tags (a music note without one), the title (the tags', else the list's or the
  file's name), artist and album, the state (Paused, Loading ..., Interrupted by a sound, Could
  not play) and the place in the queue. "Nothing queued" while there is no queue; the buttons are
  then greyed out.
* The position slider seeks when it is let go; the volume slider sets the device's volume when it
  is let go, the same one as Settings, Sound (stored after 10 s). A slider that is held is not set
  by the next answer.
* Shuffle and Repeat (off, all, one; a tap goes on to the next) are highlighted while on.
* "Up next": the next 20 songs in the play order (shuffled when shuffle is on, from the first again
  after the last with repeat), numbered by their place in the queue, "and N more" past them; hidden
  when nothing comes. Before a song's tags are read its title is the list's (the file name, a
  playlist's `#EXTINF`).
* A song that is skipped (it cannot be played) shows its message as a toast.
* Music Assistant (Sendspin, only where `/api/sendspin` answers): while its music is what the
  device's Player page shows, a line "Music Assistant · <group>" under the tags, the buttons
  control Music Assistant, a live stream greys the position out, "Volume 8, muted by Music
  Assistant" while it muted the device, no "Up next". "Switch group" next to Repeat while Music
  Assistant takes it (the device joins the next group that plays). A card "Music Assistant" under
  the page: switches "Sendspin: play from Music Assistant" and "Allow unpaired", the state
  (waiting, pairing, connected, not paired in red), server (", paired"), group, stream ("FLAC,
  48 kHz, mono") and delay (set in Music Assistant), "Forget pairings" (after a question). The
  pairing code is never on the web: it shows on the device's screen.
* AirPlay (only where `/api/airplay` answers): while a sender's music is what the device's Player
  page shows, a line "AirPlay" under the tags, the buttons go to the sender's remote control, the
  position is greyed out, Shuffle, Repeat and Switch group are hidden, "muted by the sender" while it
  muted the device. A card "AirPlay" under Music Assistant's: the switch "AirPlay: play from an
  iPhone, iPad or Mac", the state (waiting, connected, playing) and with a sender its address and
  client, whether it has a remote control and the stream ("ALAC, 44.1 kHz, 2 channels (played mono)").

* `GET /api/player` (web UI login): `{"state": "idle"|"playing"|"paused"|"failed"|"buffering"|"interrupted",
  "position_ms", "duration_ms", "index", "count", "shuffle", "repeat": "off"|"all"|"one", "volume",
  "title", "artist", "album", "error", "error_serial", "cover_serial", "source": "device"|"music_assistant"|"airplay",
  "group", "can_seek", "can_switch", "muted", "next": [title, ...]}`.
* `POST /api/player` with any of `action=toggle|next|previous|stop|switch`, `seek=<ms>`, `shuffle=1|0`,
  `repeat=off|all|one`, `volume=0..100`; answers like GET, 400 with `error` for a wrong value.
* `GET /api/sendspin` (web UI login, only with `CONFIG_HC_SENDSPIN`): `{"state": "off"|"waiting"|"pairing"|
  "not_paired"|"connected", "enabled", "unpaired", "paired", "server", "group", "codec", "rate",
  "channels", "delay_ms"}`; `POST /api/sendspin` with any of `enabled=1|0`, `unpaired=1|0`,
  `action=forget`; answers like GET. Pushed on the live socket like `/api/player`.
* `GET /api/airplay` (web UI login, only with `CONFIG_HC_AIRPLAY`): `{"state": "off"|"waiting"|"connected"|
  "playing", "enabled", "sender", "client", "controls", "codec", "rate", "channels"}`; `POST /api/airplay`
  with `enabled=1|0`; answers like GET. Pushed on the live socket like `/api/player`.
* `GET /api/player/cover`: the cover as it is in the file (JPEG or PNG), 404 without one; the
  page asks again when `cover_serial` changes.
* All 404 without the player (the recovery app).

### 4.3 Live updates and sessions

A page that shows a state which changes (Status, the setup's last step, Wi-Fi, Hotspot, Home
Assistant, Time, Player, SD card) loads it once with its GET and then follows it on **one
WebSocket per tab**, `GET /api/live` (`components/webserver/src/live.cpp`, `live()` in
`web/app.js`). No page asks every few seconds any more.

* The browser sends a text frame with the path of the GET it shows (`/api/player`), an empty frame
  for none: on a page change and while the tab is hidden. The device answers with
  `{"path": "/api/player", "state": <the GET's answer>}` at once, then again whenever the answer
  changes. It looks every second for Player, Time, Wi-Fi and Hotspot, every 2 s for Home Assistant
  and the SD card, every 3 s for Status. The page drops a frame whose path is not its own (one still
  on its way after a page change).
* The login is checked before the handshake (401 without it) and on every check afterwards: a
  logout closes the socket of its browser, "Log out everywhere", a new password or an expired
  session close every socket of that login.
* The device sends `{}` after 10 s without a frame (also to a hidden tab). The browser sends nothing
  while it follows a page, so a socket that died without a close (the device restarted, the laptop
  slept) is found that way: after 25 s without a frame the app opens a new one. A socket that
  closes is opened again after 1, 2, 4 ... 10 s and asks for its path again. At most 8 live sockets.
* The recovery app has no WebSocket support (its partition is full): `/api/status` says
  `"live": false` there, and `live()` asks with the GET every 3 s instead (not while the tab is
  hidden, not while the last one waits).

The device's sessions (`components/webserver/src/idle.cpp`): a connection the browser keeps open
after a request is closed by the device after **30 s without a byte** either way, so browsers that
went away without closing theirs (a laptop that sleeps, a phone that leaves the network) do not
pile up. Not the live socket (silent while nothing changes; TCP keep-alive finds a dead one: 30 s,
then 3 probes 5 s apart) and not a long response. 12 sessions; with all taken the least recently
used one is closed for a new client (2026-10-31: before the session budget fit the sockets, 11
abandoned sessions locked the web UI out).

Long responses run on a task of their own (`hc/webserver/async.hpp`), so they do not hold the other
requests: the SD card's file download and upload, `files.zip`, the Player's cover and the camera's
MJPEG stream. At most 3 at once; a fourth runs as before, on the server's task (a fourth stream
gets 503). Firmware and file system uploads stay on the server's task (a flash write stops the
cache anyway).

## 5. Firmware update

* **Update form**: the System page and the recovery page take a firmware image and a
  file system image, either as a file upload or as a URL the device downloads from.
* **OTA over the network**: the same authenticated endpoints take the raw
  image as the request body (`POST /api/update/firmware`, `/api/update/filesystem`), so `curl
  --data-binary` or `tools/update.py` push a build without a browser. `POST /api/update/url`
  makes the device download the image (http or https, common CA bundle, redirects followed);
  `GET /api/update` reports the app, what it can write and the progress. On a 4 MB board the
  main firmware answers 409 with `"recovery": true`; the page and the script restart the device
  into the recovery app (`POST /api/restart` with `to=recovery`) and send the image there.
* **Checks before writing**: a firmware image must be an app image for this chip whose project
  is `hassctrl` (the recovery app and other firmware are refused); a file system image must carry
  the LittleFS magic. Only then is anything erased. A firmware image must also be built for this
  board: every image carries the board name right after `esp_app_desc_t` (ESP-IDF's custom app
  description, `hc::board::ImageTag`), so a T4 image on the WT32 is refused with "the firmware is
  for the TTGO T4, this is the WT32-SC01".
* The firmware image goes to the inactive OTA partition and is booted after a check. If the new
  firmware does not confirm itself after boot, the bootloader rolls back (ESP-IDF app rollback).
* **Flash budget**: two OTA partitions on the 4 MB boards would leave about 1.9 MB per firmware
  image and little room for LittleFS, so they carry one OTA partition and the recovery app, see
  [architecture.md](../../architecture.md) section 9.5.

## 6. HTTPS

* Cancelled: there will be no HTTPS web server. The web UI is plain HTTP only, with no
  certificate and no HTTPS option in the settings.
* TLS stays in use as a client: `wss://` to Home Assistant, camera snapshots over https and the
  update download by URL. For this the main firmware keeps mbedTLS in PSRAM
  (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC` in `sdkconfig.main`): a `wss://` connection with
  certificate check runs on the WT32 with 19 KB internal RAM left during the handshake. The
  recovery app keeps mbedTLS in internal RAM (it must run without PSRAM).

## 7. Open points

None.
