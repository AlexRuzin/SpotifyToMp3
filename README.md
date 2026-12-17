# SpotifyToMp3
Uses the Spotify Web API to control playback on a certain device (i.e. local Spotify player), binds to an audio device using WASAPI / PortAudio and records the stream to MP3 (LAME) or FLAC (libFLAC).

## HowTo
This application will allow you to search for playlists, enumerate the tracks, and write them to MP3 or FLAC files. It is highly recommended to set 320kbps on the Spotify player (requires premium). 

Make sure to set ```defaultSpotifyDevice```. It's recommended to use something like VB-Audio Cable to route audio signals from Spotify directly into the SpotifyToMp3.

### Stopping and resuming
Press **Ctrl+C** to stop. During a recording, the app pauses Spotify, deletes the unfinished track and exits; only fully recorded tracks stay in the playlist folder. Press Ctrl+C a second time to quit immediately instead.

Each track is recorded to ```<name>.mp3.part``` (or ```.flac.part```) and only renamed to its real name once it is finished, so a file with the normal extension is always a complete track, even after a crash. Leftover ```.part``` files are deleted on the next run.

To continue, just run the app again with the same playlist. With ```resume=true``` (the default) it checks every track against the playlist folder: tracks that already have a finished file are skipped and only the missing ones are recorded. This also works when songs were added to the playlist since the last run, wherever they were inserted; the track list printed before recording marks each one ```[have]``` or ```[new]```. When every track is already there, it says so and exits. A track counts as finished in any format, so you can switch ```outputFormat``` between runs and the folder keeps accumulating (new tracks use the new format). While ```resume=true```, the playlist folder is never deleted; to start a playlist over, set ```resume=false``` (with ```cleanPlaylistFolder=true``` to delete the old recordings first) or delete its folder yourself. ```playlistTrackOffset``` above 0 overrides resume.

### Picking up added tracks
Recording a long playlist takes as long as playing it, and songs are often added in the meantime. When the last track is done, the app checks the playlist again. If it changed, the app lists it again and records any tracks it doesn't have yet. It repeats this until a check finds nothing new. To spot a change, it compares Spotify's playlist ```snapshot_id```, so a check of an unchanged playlist is a single request.

To follow a playlist that keeps growing, set ```watchIntervalMinutes``` (for example ```30```). Once the playlist is recorded, the app stays running, checks the playlist at that interval, and records what was added, until you press Ctrl+C. A failed check (network down, Spotify closed) is logged and tried again at the next interval. Watching only adds recordings: tracks removed from the playlist keep their files.

### Network errors
Spotify requests that fail for a reason that usually goes away on its own are retried. That covers DNS failures, connection drops, timeouts, HTTP 429 (rate limited) and HTTP 5xx. The waits are 2, 4, 8, 16, 30 and 30 seconds, about a minute and a half in total, and a ```Retry-After``` from Spotify is honored. Each retry is logged with the request and curl's detail, for example ```CURL error 6 (Could not resolve host: api.spotify.com) from PUT https://api.spotify.com/v1/me/player/pause?device_id=...; retry 1/6 in 2s```. Any other HTTP error is logged once with its status and response body. If the background token refresh still fails after its retries, it tries again every minute while the current access token is valid, and only stops the app when the token is about to expire.

### Choosing devices
Two different devices are involved:

| Setting | What it is | Typical value |
|---|---|---|
| ```defaultSpotifyDevice``` | The Spotify Connect device the app tells to play: the Spotify app on your PC | Your computer's name, as shown in Spotify's "Connect to a device" menu. Must match exactly (case-sensitive). |
| ```defaultAudioDevice``` | The input the app records from | ```CABLE Output```. Part of the name is enough; the first input device containing it is used. |

To see the values you can use, open Spotify on the PC, then run:
```
SpotifyToMp3.exe --list-devices
```
It prints every audio input device (with its index, audio API, channels and sample rate) and every Spotify Connect device that is online, and marks the ones your current config.ini selects. It logs in to Spotify the same way a normal run does. Only input devices are listed and matched, so VB-Cable's playback side ("CABLE Input") is never picked by mistake.

Run ```SpotifyToMp3.exe --help``` for all options.

Compile in x86 to prevent issues with LAME encoder. 

### Output format
Set ```outputFormat``` in config.ini to ```mp3``` (default) or ```flac```.

| Format | Encoding | Tags |
|---|---|---|
| ```mp3``` | CBR via LAME, 320 kbps by default (```mp3Bitrate```) | ID3v2.3 with UTF-16 text, so accented names and emoji show correctly. No ID3v1 tag, since it can only hold Latin-1. |
| ```flac``` | Lossless via libFLAC; 24-bit and compression level 5 by default (```flacBitDepth```, ```flacCompression```) | Vorbis comments (UTF-8): ```TITLE```, ```ARTIST```, ```ALBUM```, ```DATE``` |

FLAC files are larger but keep exactly what was recorded, so you can convert them to any format later without a second round of quality loss. libFLAC is listed in vcpkg.json, so Visual Studio installs it on the next build.

To add another format, derive a class from ```audioEncoder``` (see ```audioEncoder.h```) and register it in ```audioEncoder.cpp```.

### Spotify login
Spotify uses OAuth2. The app handles the whole login itself: the first time you run it, it opens your browser, you log in, and it saves a refresh token in Windows Credential Manager. After that it starts without asking.

#### One-time setup
1. In the [Spotify developer dashboard](https://developer.spotify.com/dashboard), create an app or open your existing one. Under **Settings**:
   - Add the Redirect URI ```http://127.0.0.1:8888/callback```. It must match exactly: use ```127.0.0.1```, not ```localhost```, and no trailing slash. To use another port, set ```redirectPort``` in config.ini and change the port in the URI to match.
   - Tick **Web API** as one of the APIs the app uses.
2. Copy ```config.ini.example``` to ```config.ini```, then put the app's **Client ID** and **Client Secret** into ```clientId``` and ```clientSecret```. Leave ```refreshToken=``` empty. config.ini is excluded from git, so your secret stays local.

The app looks for config.ini next to the executable first, then in each parent folder.

#### First run
1. Start SpotifyToMp3. Because ```refreshToken``` is empty, it opens your browser to Spotify's login page. If the browser doesn't open, the app prints the URL so you can open it yourself.
2. Log in and approve access. The app asks to read and control playback, read the currently playing track, and read private and collaborative playlists.
3. When the page says "Login complete", go back to the app. It has saved the refresh token and carries on.

The app waits up to 3 minutes for you to finish logging in, then stops with a timeout error.

#### Where the refresh token is kept
The refresh token gives full access to your Spotify account, so by default it is not stored in config.ini. ```tokenStorage``` in config.ini controls where it goes:

| ```tokenStorage``` | Where | Browser login |
|---|---|---|
| ```credman``` (default) | Windows Credential Manager, encrypted and readable only by your Windows account. It appears under Control Panel → Credential Manager → Windows Credentials as ```SpotifyToMp3/<clientId>```. | Once |
| ```memory``` | Only inside the running app; never written anywhere | Every run |
| ```config``` | Plain text on the ```refreshToken=``` line of config.ini | Once |

A token typed into ```refreshToken=``` is always used first. With ```credman```, the app moves it into Credential Manager on startup and clears the line in config.ini; only that line is changed. This is how ```tools/getRefreshToken.ps1``` and manual setup keep working.

If you're upgrading from a version that saved the token in config.ini, you don't need to do anything. On the first start the app logs "Moved the refresh token from config.ini into Windows Credential Manager", and the ```refreshToken=``` line is empty afterwards.

#### After that
- The app gets a new access token every ```accessTokenRefresh``` minutes in a background thread. 15 minutes should suffice.
- If Spotify issues a new refresh token during one of those refreshes, the app saves it in the same place, so the stored token never goes stale.
- If Spotify rejects the saved token (for example, you removed the app's access in your Spotify account settings), the app opens the browser login again on the next start.
- To force a fresh login, delete the ```SpotifyToMp3/<clientId>``` entry in Credential Manager (or run ```cmdkey /delete:SpotifyToMp3/<clientId>```). With ```tokenStorage=config```, clear the ```refreshToken=``` line instead.

#### Troubleshooting
- **```INVALID_CLIENT: Invalid redirect URI```** in the browser: the Redirect URI in the dashboard doesn't exactly match ```http://127.0.0.1:<port>/callback```.
- **"Failed to listen on 127.0.0.1:8888 (is the port already in use?)"**: another program is using the port. Pick another one with ```redirectPort``` in config.ini, and update the dashboard to match.
- **"Set clientId and clientSecret"**: one of them is empty or still a ```<...>``` placeholder.
- **"Could not read the refresh token from Windows Credential Manager"**: Credential Manager isn't available (for example, under some restricted accounts). Set ```tokenStorage=config``` to keep the token in config.ini instead.

### Fallback: tools/getRefreshToken.ps1
If the built-in login doesn't work for you, ```tools/getRefreshToken.ps1``` does the same login from PowerShell and writes the refresh token into config.ini. It's also useful for setting the token up before you run the app, or for checking whether a login problem is in the app or in your Spotify app settings.

It needs the same one-time setup as above, and Windows, because it opens your browser and listens on a local port. config.ini must have a ```refreshToken=``` line; it can be empty or hold an old token, which gets replaced.

From a Windows PowerShell or cmd window in the repo root (not WSL), run:
```
powershell -ExecutionPolicy Bypass -File tools\getRefreshToken.ps1
```

Log in in the browser window that opens. When the page says "Done", the token has been saved to config.ini. On its next start the app uses it and, with the default ```tokenStorage=credman```, moves it into Credential Manager and clears it from config.ini.

Optional parameters:
```
# Use a config.ini somewhere else (default: config.ini in the repo root)
powershell -ExecutionPolicy Bypass -File tools\getRefreshToken.ps1 -ConfigPath C:\path\to\config.ini

# Use another port (also change the Redirect URI in the dashboard to match)
powershell -ExecutionPolicy Bypass -File tools\getRefreshToken.ps1 -Port 9000
```

## Config.ini Sample
The same settings are in ```config.ini.example``` in the repo root, ready to copy.

All settings go in the ```[api]``` section. Only ```clientId```, ```clientSecret```, ```defaultSpotifyDevice``` and ```defaultAudioDevice``` are required; everything else can be left out to use the default shown. Numbers and true/false values are checked on startup, and the app stops with a message naming the setting if one is invalid.

```
[api]

# ---- Spotify app & login ----
clientId=<client ID>
clientSecret=<client Secret>

# Leave empty. The browser login stores the token in Windows Credential Manager.
# A token put here is used first, then moved into Credential Manager (with tokenStorage=credman)
refreshToken=

# Where to keep the refresh token: credman (default), memory, or config
tokenStorage=credman

# Port for the login redirect: http://127.0.0.1:<port>/callback (1-65535, default 8888)
redirectPort=8888

# Seconds to wait for you to finish the browser login (30-3600, default 180)
loginTimeout=180

# Minutes between access token refreshes (1-59; 0 or unset = 30). Tokens expire after 60.
accessTokenRefresh=15

# ---- Playlist ----
# search: pick a playlist interactively. static: use playlistSearch/playlistAuthor. id: enter a playlist ID
mode=search
playlistSearch=Melodic Techno
playlistAuthor=Silhouettes

# Start at this track number (0 = first). Use it to resume an interrupted run.
playlistTrackOffset=0

# ---- Devices ----
# Spotify Connect device to play on
defaultSpotifyDevice=<device hostname>

# Input device to record from; a virtual cable works best
defaultAudioDevice=CABLE Output

# ---- Output ----
# Recording format: mp3 (default) or flac
outputFormat=mp3

# MP3 bitrate in kbps: 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256 or 320 (default)
mp3Bitrate=320

# FLAC compression, 0 (fastest) to 8 (smallest). Always lossless; only file size and speed change. Default 5
flacCompression=5

# FLAC bit depth: 16 or 24 (default)
flacBitDepth=24

# Folder for the playlist folders (created if missing). A relative path is relative to the folder
# holding config.ini; an absolute path such as D:\Music\Spotify is used as-is. Default ./playlists
outputDirectory=./playlists

# Skip tracks that are already recorded: every track with a finished file in the playlist folder (in
# any format, so switching mp3/flac keeps them) is skipped, and only new or missing tracks are recorded.
# Running a playlist again picks up songs added since the last run. playlistTrackOffset > 0 overrides this.
# Set to false to record the whole playlist again. Default true
resume=true

# Only with resume=false: delete the playlist's folder (and all earlier recordings in it) before
# recording from track 0. With resume=true the folder is never deleted. Default true
cleanPlaylistFolder=true

# Pause before each track in milliseconds, so the audio device and Spotify settle (0-60000, default 3000)
trackDelayMs=3000

# Keep running after the playlist is recorded and check it for added tracks every this many minutes,
# recording any new ones, until Ctrl+C (1-1440). 0 = exit when done (default). Either way, the playlist
# is checked once more right after recording, for tracks added during the run.
watchIntervalMinutes=0

# ---- Logging ----
# debug, info (default), warn or error
logLevel=info

# Prefix log lines with the time (default false)
logTimestamps=false
```
