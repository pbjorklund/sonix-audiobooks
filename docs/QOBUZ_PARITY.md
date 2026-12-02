# Qobuz parity on the original HiBy R1

Give Qobuz listeners the ways to keep, find, and play music offline that Sonix added for TIDAL through [v1.3.1.25](https://github.com/pbjorklund/sonix-audiobooks/releases/tag/v1.3.1.25). Match the user-visible behavior while keeping Qobuz's own account, catalogue IDs, and quality formats. This is an implementation spec, not evidence of Qobuz approval or device verification.

## Starting point and provider limits

Qobuz already has sign-in, format selection, search and catalogue views, favourites, playlists, progressive streaming, prefetch, and a stream cache. Keep those working. Start from the [Qobuz page](../sonix-player/src/gui/streaming/qobuzpage.c), [provider client](../sonix-player/src/system/streaming/qobuz.c) and [cache](../sonix-player/src/system/streaming/qobuzcache.c). Today, logout clears the stream cache; kept downloads need a separate account and retention policy.

Keep credentials out of firmware and tokens and signed URLs out of logs.

### What the public documentation supports

| Capability | Decision |
| --- | --- |
| Partner catalogue and playback | [Qobuz's manufacturer page](https://www.qobuz.com/us-en/page/annonceurs-partenariats) directs integration inquiries to `api@qobuz.com`. I found no Qobuz-published public API reference, self-serve app registration, or Connect receiver SDK. The [OpenAPI material indexed by APIs.io](https://github.com/api-evangelist/qobuz) is explicitly a third-party profile. Sonix already calls Qobuz for catalogue data, favourites, playlists and stream URLs; that code shows what the client attempts, not what Qobuz approves for distribution. Confirm access before adding new live calls or distributing a new integration. |
| Subscription Import | [Qobuz's US terms, definitions and subscription conditions](https://www.qobuz.com/us-en/legal/terms) describe temporary encrypted storage in Qobuz applications, no transfer of imported music to other media, renewal of offline access after 30 days, and loss of access at subscription expiry. This is not a contract for Sonix to save streams as ordinary FLAC files. Keep live subscription downloads, replacements, bulk pulls and Music scanner visibility out of scope unless an approved partner contract explicitly covers them. If approved, use its entitlement, expiry, logout and storage rules. |
| Purchased files and local features | [Qobuz's store download guide](https://help.qobuz.com/en/articles/10168-how-to-download-albums-tracks-collections-or-complete-works) explains how to export purchases; [its storage guide](https://www.qobuz.com/us-en/magazine/story/2025/01/28/how-to-store-your-purchased-qobuz-files/) distinguishes purchases from subscription Import. Start with files the listener put on the SD card, using non-owning links, local playback, artwork and lyrics sidecars. Keep local bookmarks separate from favourites. Do not promise purchase-library sync or on-device store downloads without a supported contract. UI, startup and transfer logic can be tested using local fixtures. |

### Qobuz Connect is a separate receiver feature

[Qobuz Connect](https://help.qobuz.com/en/articles/307885-what-is-qobuz-connect) would let the official Qobuz app select the R1 as the output and control playback. A compatible receiver streams [directly from Qobuz's servers](https://help.qobuz.com/en/articles/602448-how-to-listen-to-qobuz) at up to 24-bit/192 kHz. Qobuz requires the app and receiver on the [same local network](https://help.qobuz.com/en/articles/313543-does-qobuz-connect-work-with-wi-fi-and-bluetooth), over Wi-Fi or Ethernet, not Bluetooth. Connect does not supply an offline download contract.

The [HiBy R1 manual](https://wiki.hiby.com/en/docs/products/audio_player/hiby_r1/guide/) documents built-in Qobuz login, AirPlay and DLNA. It does not document Qobuz Connect, and HiBy was not listed on the [Qobuz Connect brand list](https://help.qobuz.com/en/articles/314578-list-of-brands-integrated-into-qobuz-connect) when checked. That does not rule out a future or private integration. [StreamUnlimited](https://www.streamunlimited.com/qobuz-connect-now-available-via-streamsdk/) offers Connect for its StreamSDK partners and describes a Qobuz certification process. Neither that offering nor HiBy's stock Qobuz client establishes that Sonix can ship a receiver on the R1. [PiBuZ](https://github.com/PhilipVinc/pibuz) is a community receiver for Linux hardware that explicitly says it is not certified. Its documented ARM build is a feasibility lead, not evidence of MIPS compatibility, provider approval, or a supported distribution path.

Ask Qobuz whether an open-source replacement firmware can be approved for native streaming, offline Import and/or Connect, and which of those require separate approval. For Connect, ask about a receiver SDK or specification, certification, firmware redistribution, and support for the R1's MIPS/Linux target with glibc 2.22. If approved and technically viable, verify discovery, play/pause, seek, queue and output handoff from the official app, disconnect and reconnect, and actual output format on the R1. For phone control today, test Sonix's existing AirPlay receiver from an Apple device; DLNA is another option with a compatible controller. Neither should be presented as Connect or as equivalent in audio quality or behavior. No device test or partner outreach was performed for this research.

No play reporting or royalty claims: Sonix did not ship either for TIDAL. Preserve the shared Sleep Timer and Single-ear audio behaviors where the current playback mode supports them. Firmware publication is separate from implementation.

## Requirements and acceptance

### 1. Browse, play and retry

- Keep Qobuz under **Streaming** and give it direct **Home** access without displacing TIDAL or Audiobookshelf. Add **Downloads** and **Saved for later** to Qobuz. Preserve existing search, artist and featured views, favourites, playlists and account operations. Translate new labels in the R1 resources.
- On track tap, show **Loading…** immediately and reject repeated taps during startup. End loading when the decoder starts or an error is shown. On failure, keep the album or playlist open for retry. Preserve progressive playback, queue order and prefetch. Ignore stale completions after navigation or supersession.
- **Verify:** Delay URL resolution and first audio separately; a burst of taps starts one selected track and reaches PCM. Force an error and retry in place. Open each source and check labels, Back, empty views and errors on the R1 layout.

### 2. Keep music and replace it safely

- Queue explicit track, album and playlist downloads in the background. Walk every page, deduplicate overlapping jobs, and avoid a small fixed queue cap. Show progress, completion and retryable failures without autoplay. One failure must not strand later jobs. Incomplete files never appear as downloads. Restore completed copies after a reboot; interrupted jobs must resume safely or be clearly retryable.
- Keep streaming and download quality separate. Use Qobuz format IDs and record actual quality or mark it unknown; a FLAC extension cannot distinguish resolutions. Reuse a valid same-quality copy. Confirm an explicit quality change and keep the owned old copy playable until the replacement is verified and published. Never modify a linked import. Make unavailable quality or allowed fallback visible.
- **Verify:** Queue overlapping requests across pages and beyond 128 tracks. Interrupt and retry with no refetch of verified copies. Exercise same-quality reuse, confirmation cancellation, upgrade and downgrade, actual format differing from the request, and a failed replacement that retains a byte-identical playable original.

### 3. Browse and play from the card

- Separate kept files from evictable stream cache. Show offline albums, playlists and tracks with cached metadata and art or a placeholder, per-row download indicators, and grouped album views. Opening and playing Downloads must require no catalogue, art, manifest, or stream request. Indicate missing files rather than silently streaming them.
- Store individual downloads with their album. Reuse a single copy for playlist memberships while preserving order and repeated entries. When an album needs an owned playlist-only copy at the same quality, move it into album storage without fetching audio again. Keep references consistent if promotion is interrupted and do not move a file in active use. If provider policy permits scanning, expose kept music with metadata in normal Music and avoid duplicate copies.
- Remove only verified Sonix-owned bytes unused by retained collections and active playback. Removing a link removes the reference only. Clearing the stream cache must leave the kept library intact.
- **Verify:** Disable Wi-Fi and reboot, then play from each Downloads view, seek and advance in order. Check missing copies, artwork, removal and cache clearing. Compare file hashes, playlist order and media-request counts before and after promotion, including after an interrupted move. Verify normal Music scanning where permitted.

### 4. Link existing SD albums without taking ownership

- Offer **Auto-link albums on SD** in Favourite albums, Saved for later, and search, artist and featured album lists. Show **Folder found on SD** separately from the linked state. Cover the full Favourites collection and the loaded results of other lists at minimum. Distinguish new links, already-linked tracks, and folders with no safe match.
- Prefer exact provider album and track IDs where available. Without IDs, require a unique release and corroborating disc, track, artist and title evidence. Reject conflicts, ambiguous editions, symlink escapes and matches based solely on a similar title. Use approved SD music roots. A link may read the source file but must never move, retag, overwrite or delete it.
- **Verify:** Exercise a numbered album, multi-disc paths, an already-linked album, a conflicting ID, ambiguous candidates, a missing track and an out-of-root path. Linking issues zero audio requests and source hashes stay unchanged after unlinking. The existing TIDAL host fixture passes; the reported physical-card mismatch has not been reproduced. Do not copy filename assumptions from TIDAL as the Qobuz contract.

### 5. Save albums and queue whole collections

- Keep **Saved for later**, **Favourites** and **Downloads** independent. Use a supported Qobuz account collection only if it offers a distinct bookmark operation; otherwise label and store local bookmarks. Browse cached saved albums offline within the correct scope. Adding or removing a bookmark must leave favourites and downloads unchanged.
- Offer **Download all albums** in Favourite albums and Saved for later. Confirm before queuing. Walk the full collection, including local bookmarks in Saved for later, deduplicate albums and tracks, and queue missing tracks only. Preserve existing quality, links and playlist copies. Report partial failures and continue with later valid albums.
- **Verify:** Reopen a bookmark offline after reboot and independently change its favourite status. Seed multiple pages of both collections, overlap, a failing album, and a kept copy at another quality. Cancellation queues nothing; confirmation queues all missing tracks from valid albums, including beyond visible rows, with no favourite or bookmark mutations and no replacement fetches.

### 6. Refresh kept metadata and show lyrics

- An explicit **Refresh** updates allowed metadata and owned artwork and can fill missing lyrics. It must not download audio again or write into linked folders. Reuse the shared Now Playing lyrics view: menu and cover swipe, timed highlighting and tap-to-seek, plain text, and saved sidecars offline. Optional LRCLIB lookup uses the existing prompt and is independent of Qobuz.
- **Verify:** Refresh offline and recover online without changing audio hashes. Play both timed and plain lyrics fixtures from local storage, seek by line, and test a stream separately. Missing lyrics must not block playback.

## Storage and performance

- Keep Qobuz state separate from TIDAL, Audiobookshelf, and imported music. Bind jobs, metadata and links to their card/account scope. Before publishing a file or applying a callback, recheck that scope. Test card removal, card swap, account change and logout during work. Never expose one account's private collections through another or write a stale job into a replacement card.
- Stage downloads in temporary files and publish verified copies. Reject unsafe paths and symlink escapes on both reads and writes. Reuse compatible shared code for player, art and lyrics without changing the existing providers' behavior.
- Run transfers off the UI thread. Use static list badges and update on queue, playlist or visible-row changes; avoid repeated card scans. Keep live progress in the relevant views and startup loading independent. Compare idle and active host probes; battery claims require device measurements.

## Delivery and proof

Start with local linking, bookmarks, playback startup and local lyrics. Develop queue and replacement behavior against fixtures. Enable kept subscription files, bulk downloads and provider refresh only to the extent an approved provider and storage contract allows. Verify startup, navigation and lyrics against both local files and streams. Treat Connect as an independent receiver project if the partner and platform checks pass.

Use [TIDAL's UI smoke tests](../tools/tidal-downloads-ui-smoke.sh) and [queue tests](../tools/tidalkeep-test.sh) as behavior references. Add Qobuz fixtures and run existing streaming regressions, the MIPS target build and the glibc 2.22 ABI check. Follow the [development guide](DEVELOPMENT.md) for packaging and original-R1 checks. Verify a permitted real download, offline playback after reboot, playlist order, source-preserving linking and normal Music scanning where permitted. Record host and device evidence separately.
