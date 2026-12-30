# Audiobookshelf: offline-first listening

Available in Sonix Audiobooks 0.2.0 and later. Not included in 0.1.0.

The R1 remains a standalone player. Download or link a book once, turn Wi-Fi off, and listen locally. A server connection is not required for playback, chapters, bookmarks or resume. When you choose to turn Wi-Fi on again, saved progress is reconciled automatically with Audiobookshelf. Sync never enables Wi-Fi itself and does not automatically download new books.

## Find a book on the server

Open **Streaming > Audiobookshelf** and choose your server library. **Continue listening** and **Next up in series** show up to four books each from Audiobookshelf's home shelves. Tap a cover to open book details, or tap **All books** for the full catalog and its toolbar. Use the local Audiobooks view for downloads when Wi-Fi is off.

- **Search** opens the keyboard. Enter a query and tap the magnifying-glass key to submit. This searches the whole server library, not just the visible page. Matching follows the server's search behavior, so results can match metadata beyond the title. Up to 100 books are shown; a notice appears if more results exist.
- **Filter** allows you to narrow results by Authors, Series, Genres, or Tags. **Continue listening** shows books in the selected library with unfinished audio progress on the server, including books started on another device and not yet downloaded to the R1.
- **Sort** lets you order the list by title, author, date, duration, or series.
- Group lists and ordinary/filtered book lists use virtual scrolling for fast navigation.
- **Back** returns from an author's or series' books to that group list. **All books** clears a search or filter; submitting an empty search also returns to all books.

Wi-Fi and a reachable configured server are required for this browser. It does not change the local Audiobooks views, and finding a book does not automatically download it. Author spelling, series membership and sequence come from your server's metadata; this interface does not merge duplicate author spellings.

| Library controls | Search results |
| --- | --- |
| <img src="screenshots/audiobookshelf-library.png" width="240" alt="R1 server library toolbar"> | <img src="screenshots/audiobookshelf-search.png" width="240" alt="R1 search results for hope"> |

## Which books sync?

Books downloaded through Streaming > Audiobookshelf are linked. An existing SD-card copy must first be linked through that server library; a matching title alone does not enable sync. Local-only books continue to remember their position on the R1 without sending it anywhere.

### Multiple Servers and Profiles
Starting with **0.6.0**, you can configure multiple Audiobookshelf servers. Each server is saved as a named profile (URL + token). You can switch between profiles using the profile picker. To ensure security, the player enforces same-origin checks and uses per-operation auth snapshots.

### Book Details and Covers
Before downloading, you can now view a **Book Detail** page. This provides a full overview of the book, including the narrator, series position, description, and a list of chapters. The page displays an authenticated cached cover image, which can be viewed in fullscreen. From here, you can choose to:
- **Play local**: Start playback if the book is already on the card.
- **Link existing**: Link a book already present on the SD card to the server.
- **Queue download**: Add the book to the download queue.

### Download Queue
The download queue has no preset job limit and keeps its order across restarts. From the Queue screen, you can pause, resume, cancel, remove, or retry individual downloads. If the connection drops, the queue waits before retrying.

Completed podcast transfers disappear from the Transfer queue. To free space, open podcast **Downloads**. Choose **⋮ → Remove played downloads** beside a show to clean up that show, or use the menu at the top for all shows. After confirmation, Sonix deletes local copies of finished episodes for the current account. It keeps unfinished downloads, the episode in use, and listening progress.

### Server-Specific Downloads
If a book is available on multiple configured servers, you can explicitly choose to "Download anyway from this server," allowing you to override the default profile for a specific book.

## Now Playing indicator

The compact, centered status above the artwork identifies the current audiobook:

| Status | Meaning |
| --- | --- |
| Local book: not linked | Resume is local to this R1/card. |
| Checking link | The background worker is resolving this book's link. |
| Linked / upload pending | A link exists; the saved checkpoint has not yet been acknowledged by the server. |
| Waiting for Wi-Fi | The book is linked and has unacknowledged local progress. Keep listening offline. |
| Syncing | A progress upload is in flight. |
| Synced | The server acknowledged the latest **saved checkpoint**, not necessarily the fraction of a second currently playing. |
| Synced (offline) | That checkpoint was acknowledged previously; Wi-Fi is now off. Further listening will create pending progress. |
| Retry pending | The server or link could not be used. The local resume remains saved; online retries are automatic. Check Wi-Fi, the server address/token, and the link if this persists. |
| Other server / setup needed | The saved link cannot be used with the current server configuration. |

The indicator is hidden for music. Its label reads a small in-memory snapshot; it does not do HTTP or read the SD card on the UI thread.

## Offline behavior and timing

- Normal local checkpoints are saved about every 10 seconds while position changes. Pause, seek/stop transitions and normal shutdown flush deliberate checkpoints. Sudden power loss can still lose the interval since the last successful save.
- Switching between several linked books does not replace a single pending RAM slot. Each book's saved position remains available for upload.
- A backward seek is a new position: 61 minutes -> 5 minutes resumes and uploads 5 minutes, not the furthest position reached.
- Failed uploads leave the saved checkpoint pending. Reboot does not discard it. A deleted or unavailable card cannot provide its pending checkpoints until it is inserted again.
- With Wi-Fi off, the worker sleeps until a local checkpoint/status request or a Wi-Fi-change notification. It makes no HTTP attempts and has no periodic retry timer in that state.
- With Wi-Fi enabled, background checks run roughly every 15 seconds. Pending attempts for a book are spaced about a minute apart; pause/stop can request an earlier attempt. Already-synced linked books are checked about every five minutes, and sooner on reconnect, so phone progress can arrive even without further R1 listening. Requests run serially, up to eight books per pass. Network association and server response time can add delay. The Wi-Fi toggle is not proof of server reachability: a verified server response is required before showing Synced.
- These checks are independent of having the audiobook page open. No directory rescan, audio decoding or list allocation is needed to find pending saved checkpoints.

## Audiobookshelf podcasts

Open **Streaming → Audiobookshelf → Podcasts**, then choose a podcast library. **Shows** lists the library's shows and lets you search by show name. **Latest episodes → To hear** shows the 50 newest unfinished episodes across all shows in that library. Open an episode to play it, queue a download, or mark it heard or unheard.

By default, Sonix saves the **five newest unfinished episodes** across all shows in the library. Under **Podcast settings → Auto-download latest**, choose **Off**, **1**, **3**, **5**, **10**, **20** or **50**. Sonix remembers your choice for this account, library and card. Updating Sonix keeps your previous choice, including **Off**.

Sonix checks for new episodes when you browse or refresh the library, when Wi-Fi reconnects and about every 15 minutes while online. **Play next → Oldest** changes playback order only. Automatic downloads still start with the newest episode. Saved episodes count toward the limit. Once the new set is ready, Sonix can remove older automatic copies that you haven't started. Choosing **Off** stops automatic transfers without deleting saved copies.

In **Latest episodes**, choose **⋮ → Download unfinished episodes** to queue from those 50, even from the second page. Sonix skips episodes already saved or queued without adding older ones in their place. To download every unfinished episode of one show, open it under **Shows** and use the same action. Neither action removes existing downloads or cancels earlier requests.

Play uses the SD copy when one is available. Otherwise it reads the episode from Audiobookshelf over Wi-Fi. MP3 can start while the file arrives; a container that needs metadata at the end may take longer to prepare. This uses the Audiobookshelf profile, not a Podcast Index key. Server transcoding and subscription management are not supported.

Open **Downloaded episodes** at the Audiobookshelf root to play without Wi-Fi, including after a reboot. The **Downloads** row opens the queue; clearing queue history does not delete completed audio.

**Remove played episodes** is **On** by default. When you finish an episode, mark it as heard or sync a finish from another device, Sonix removes the automatic copy once it's no longer in use. It keeps manual downloads and listening progress. Turn this setting off to keep played copies even when new episodes arrive.

To skip an episode, choose **⋮ → Mark as heard**. Use **Mark as not heard** to put it back in **To hear**.

Choose **⋮ → Delete download** and confirm to delete just the device copy. This keeps your place and the episode on Audiobookshelf. If someone deletes the episode from the server, Sonix can still remove its local copy on a later refresh.

Progress and listening time are tied to the Audiobookshelf account and episode. Sonix retains offline updates and sends them after reconnect. If you replace the profile key, verify the account by opening the library online before using its downloads offline again.

## Scope and conflicts

Progress is reconciled in both directions for linked books:

1. With plausible clocks, the **newest progress timestamp wins**. The R1 timestamps the saved listening checkpoint, not its later upload. Audiobookshelf supplies `lastUpdate`. A newer intentional rewind beats an older position farther through the book.
2. If timestamps are missing, unreliable, or identical with different positions, the **farther position through the whole book wins**. Completed counts as the end. Multipart files are compared using combined elapsed time, then mapped back to the correct local file and offset. This fallback can discard an intentional rewind when its timestamp cannot be trusted.
3. Incoming progress does not interrupt a book that is actively playing. It is retried after pausing. For a loaded, paused book, the saved resume is updated without starting audio; pressing Play loads the imported file/position. Until then the paused decoder may still display its previous position. A deliberate seek cancels that pending resume.

The clock checks use UTC epoch milliseconds, not the displayed timezone. An unset date (before 2020), a progress timestamp more than five minutes into the server's future, an R1 clock over five minutes away from the HTTP `Date` header, or a missing server date triggers the distance fallback. These are plausibility checks, not proof of historical clock accuracy: a modest past clock error may be undetectable after the clock is corrected. If a bad clock prevents HTTPS from connecting at all, the local checkpoint stays pending until connectivity is restored.

The worker reads server progress again immediately before uploading and verifies the saved result afterwards. The current Audiobookshelf API does not offer an atomic conditional progress update; another device writing in the short interval between that final read and the write is still a possible race. Avoid simultaneous live listening on two devices when exact conflict ordering matters. Invalid or unmappable server responses never discard a local checkpoint.

When the fallback selects an upload whose timestamp cannot be trusted, it omits that timestamp and lets Audiobookshelf timestamp the resolution. When an imported timestamp cannot be trusted, it is retained as unknown rather than inventing a listening date.

New manifests record the server address. Older manifests without a server field are adopted against the configured server for compatibility. Re-link after changing server/account; server-address isolation is not account-identity discovery.

In this build, linked books also report listening time. On pause, Sonix saves the time reported by the audio output in a separate local queue. The queue survives reboot and retries each session with the same ID. Sonix sends history after the server has a newer resume checkpoint, so the older session does not move your place. Replacing a profile's API key leaves sessions recorded with the old key pending; Sonix does not send them under the new key. Local bookmarks and settings are not synced.

## Implementation and validation

`AUDIOBOOK_TABLE` remains the source of local resume truth. A small `AUDIOBOOK_ABS_SYNC` table in the same card's `.local/audiobooks.db` records the last server-acknowledged file, offset and completion state. Differences are the durable pending-upload queue. A scan does not discard this acknowledgement table, and no token is stored in it.

HTTP runs outside the database lock. The acknowledgement records the snapshot actually sent; if local playback moves while the request is in flight, the newer checkpoint remains pending. Millisecond event times and revision counters survive rescans. Imports compare the exact pre-request revision and reject queued or concurrent local edits; the resume, completion state and acknowledgement update together in one transaction. Database generation checks reject responses belonging to an earlier card/catalog generation.

API behavior was checked against the [Audiobookshelf progress model](https://github.com/advplyr/audiobookshelf/blob/3563d49424d50170324de9236a24c591b6d965e9/server/models/MediaProgress.js) and [MeController](https://github.com/advplyr/audiobookshelf/blob/3563d49424d50170324de9236a24c591b6d965e9/server/controllers/MeController.js), revision `3563d49424d50170324de9236a24c591b6d965e9`. The old documented `sync-local-progress` route is no longer in that server router; the client uses GET/PATCH `/api/me/progress/<item>` instead.

Host validation includes an HTTP 503 outage followed by a player restart: the checkpoint uploads after recovery without resuming playback. Sanitizer-backed tests cover multiple books, restart, backward seek, old-response races, completion and replacement-card/server isolation. Actual R1 validation is recorded alongside the candidate artifacts in `build/abs-offline-validation/`.

The conflict simulator additionally verifies newer local rewinds, newer remote multipart rewinds, paused-position preservation, physical Play loading the imported part, missing timestamps, a future R1 timestamp, and equal timestamps with different positions. See `SONIX_ABS_CONFLICTS=1 tools/audiobookshelf-host-smoke.sh`. The R1 results below refer to the earlier offline-queue candidate, not proof of the subsequent conflict-resolution changes.

### R1 validation, October 1, 2026

Installed development candidate `011020261247` using the normal SD firmware update after verifying the staged image checksum. The installed executable matched the built executable.

- With Wi-Fi disabled, paused Beyond Exile at 876.600 seconds (14:36). Its previous server acknowledgement remained at 861.182 seconds, and Now Playing displayed "waiting for Wi-Fi".
- Enabled Wi-Fi without resuming playback. The initial request failed during network association; the saved checkpoint remained pending. Automatic retry acknowledged 876.600 seconds and the indicator changed to "synced".
- Disabled Wi-Fi again. The indicator changed to "synced (offline)" while the book remained paused. The player process did not restart during this test.
- Observed approximately 21 MiB resident memory and 27 threads before/after reconnection. This short test is not a battery-life benchmark or a long-duration leak test. Restart persistence was tested on the host, not by another R1 reboot during this sequence.

Candidate firmware SHA-256: `e05844dc88b1fe9223f3b319dc4e705b0724ab462363684fedbadc2944b9ff01`.

Installed player SHA-256: `beac901ecf002f5a5c1198f54b527cd09326ae9e394aa3f070a56bce1a2e3732`.

### Conflict-resolution candidate, October 1, 2026

Installed candidate `011020261330` through the normal update UI after checksum verification. ADB returned automatically and the installed executable matched the build. Database migration preserved all three existing linked books and left legacy event timestamps unknown rather than inventing dates.

- Host and MIPS builds passed the target ABI check. Sanitizer-backed decision/database tests, conflict simulator, existing-copy linking/upload, and outage/restart tests passed. Restart tests now enable Remember Track; startup uses the per-book checkpoint rather than a stale generic playback record.
- On the R1, resumed Beyond Exile offline, paused at 884.587 seconds (14:44), and confirmed that the new checkpoint was pending while Wi-Fi was off.
- Enabled Wi-Fi without resuming playback. Server acknowledgement matched local revision 2, position 884.587 seconds, and listening timestamp `1790879761721` exactly. The status showed Synced; all three linked books had no sync error.
- The player PID stayed unchanged through this listening/reconnect test, with 21,224 KiB resident memory and 27 threads at the final check. Left the player paused with Wi-Fi disabled. This is a short sanity check, not a long-duration stability or battery benchmark.
- Timestamp conflicts were exercised against the simulator fixture, not by fabricating progress on the user's real server. Artifacts/logs are under `build/abs-conflict-validation/`.

Firmware SHA-256: `043646ab43429d41fcd5ca4a15053aa4e0da1cc94736ea5b16b9fc195872af14`.

Installed player SHA-256: `5460c6a71fff6ff3a49f8521474e2366c55380198398e8b7593a5fc2f458fbab`.

### Public 0.2.0 packaging and status-layout check

Build `011020261348` adds only content-sized, centered layout for the status label to the conflict-resolution candidate. Host/target builds and the outage/restart smoke passed again. The exact packaged executable was verified on the R1 after updating, and the long "waiting for Wi-Fi" label was visually checked on the device with the book paused. Its background now fits the text plus five-pixel padding; longer translations wrap within the space between the side controls.

Public `r1.upt` SHA-256: `c0a1f23971497be584965a9cbd52a7783b920f6d3c63c5de426124ce61d6b390` (49,418,240 bytes).

Installed player SHA-256: `8474e7f90ff6afa2280d4efe2361fdf9b5ac34a9310becbd626e2890b042d739`.

## Schema v4 note (upstream 1.3.0 rebase)

Since the rebase onto upstream sonix-player v1.3.0, the audiobook index uses
upstream's schema v4 (`PRAGMA user_version` gated, with the rescan-on-upgrade
path). The Audiobookshelf sync state travels unchanged:

- `AUDIOBOOK_ABS_SYNC` is created beside the other card-side tables and, like
  `AUDIOBOOK_FINISHED` and `AUDIOBOOK_BOOKMARKS`, survives a rescan.
- The three `resume_*` columns ride the scan's `old_state` stash, so a rescan
  keeps each book's listening timestamp, revision and completed flag together
  with its position.
- A card last indexed by a 0.x release (schema 3 with our additions) is treated
  as outdated by v4: the first boot over it runs one full rescan, positions are
  rebuilt from the scan's stash, and the ABS linkage survives. The
  user-visible symptom is an empty Audiobooks list for the scan duration.
