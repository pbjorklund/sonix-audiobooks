# Sonix Audiobooks for the original HiBy R1

This fork extends offline listening on the original HiBy R1. It builds on the existing Audiobookshelf book features, adds Audiobookshelf podcast playback and downloads, and lets you keep TIDAL music on the SD card. Audiobookshelf reconciles listening progress when you reconnect. The firmware preserves the original R1's Bluetooth runtime and uses a separate update channel.

**Comparison:** [`yetisoldier/sonix-audiobooks@1b6fc52` (0.6.2) through `pbjorklund/sonix-audiobooks@d944571` (1.3.1.25)](https://github.com/pbjorklund/sonix-audiobooks/compare/1b6fc520de9ff55df7892aa3e715aaf6ede554f6...d944571271888fb2aec88679d5565779bad45a43). This is the net change from the current upstream merge base: 21 commits across 152 files before this document. Older history and features already in that base are excluded. See the [changelog](CHANGELOG.md) for release order.

## Audiobookshelf

- **Book discovery.** Add **Continue listening** and **Next up in series** shelves from Audiobookshelf's home data. The Continue listening filter includes unfinished books started on another device, even if they haven't been downloaded to this R1. Preserve portrait artwork and cache book-detail artwork separately from list thumbnails.
- **Book resume and listening time.** Before playing a linked book, check for a newer server position when online; fall back to the saved local position if the server is unavailable. Measure listening time at the audio output and persist it separately from resume checkpoints. Retry each session with the same ID and send it after the newer resume checkpoint is acknowledged. Local-only books remain local.
- **Podcast browsing.** Use an existing Audiobookshelf profile to browse podcast libraries, search and sort shows, see recent episodes, and filter by listening state. Open episode details to play, download, or mark the episode heard or unheard. **Play next** can start the oldest or newest unfinished episode before queuing the selected and following episodes. Finishing playback updates the visible list without a manual reload.
- **Podcast playback and offline handoff.** Start supported streams as enough audio arrives, including MP4 audio when the metadata is at the front; otherwise wait for the file. If a verified offline copy becomes available during playback, switch to it without restarting the episode. Downloads retain artwork and progress. Episode resume, completion, and listening time are scoped to the server and account, with pending updates retained for reconnect.
- **Transfers and cleanup.** Use the existing persistent book transfer queue for podcasts, without the old fixed job count. Show transfer progress on episode details and keep completed episodes out of the active transfer view. Browse downloads by show and combine Unplayed, Started, and Finished filters offline. **Remove played downloads** frees space without removing unfinished or in-use media or resetting progress.

The base already had named Audiobookshelf profiles, book details, linked-book resume sync, and a persistent book download queue. Server transcoding and Audiobookshelf podcast subscription management are out of scope. See [Audiobookshelf sync](docs/AUDIOBOOKSHELF_SYNC.md) for offline behavior and conflict rules.

## TIDAL

- **Keep downloads on the card.** Download tracks, albums, or playlists and browse them without Wi-Fi. Individual tracks go into album storage; playlists share a single copy of each downloaded track. An album download can move a matching playlist copy into album storage without fetching the audio again.
- **Reuse and replace downloads.** Link matching music already on the card without taking ownership of it. Select download quality and confirm a replacement at a different quality. Keep the old copy playable if replacement fails; leave linked imports intact. Downloaded music remains visible to normal Music scanning.
- **Saved for later and bulk downloads.** Save albums for later and browse card-backed saved entries offline. Queue tracks across all pages of an album or playlist. **Download all albums** in **Favourite albums** and **Saved for later** queues missing tracks beyond the visible page after confirmation, leaving existing copies and their quality alone. The transfer queue no longer has a fixed item count.
- **Now Playing.** Show a loading state as soon as a track is selected, block repeated taps during startup, and leave the album open if playback fails. Timed lyrics follow playback and let you seek by tapping a line. Show plain lyrics when only untimed text is available. Saved lyrics work offline.

## Player and navigation

- Put **TIDAL** and **Audiobookshelf** on Home. Move Wireless and local Audiobooks under **More** and keep all sources in **Streaming**. Update the R1 language resources and affected R3 Pro II strings. Hardware validation and releases target the original R1 only.
- Remember podcast playback speed per show for Audiobookshelf streams, downloads, and native podcast feeds. Keep audiobook speed separate.
- Replace source-specific sleep timers with one timer in Control Center and a daily schedule in Settings. Fade audio before pausing the player or stopping the active external input, as appropriate for the source.
- Add an optional **Single-ear audio** button that cycles between normal stereo, left-ear mono, and right-ear mono without changing saved mono or balance settings. Bit-perfect and DSD playback bypass it.
- Reuse decoded thumbnails and avoid repeated queue, artwork, and progress work during list updates. Bound the work needed to start playback on large podcast shows.

## Firmware and provisioning

- Package the target player and R1 resources on the official Sonix R1 runtime so the Bluetooth stack stays intact. The packer checks the base SHA-256 and player ABI, rebuilds and verifies both OTA checksum chains, checks that the kernel is unchanged, compares the unpacked player and language files with the inputs, and emits `SHA256SUMS`.
- Point the R1's internet updater at this fork. An R1 still pointed at upstream needs one SD update to switch channels. Keep keys in root-owned device userdata, outside firmware. The target player can read TIDAL application keys from `/usr/data/streaming-keys.ini`. Preserve existing Audiobookshelf profiles when provisioning.
- Document local builds, packaging, device selection, SD staging, recovery, and release checks in the [development guide](docs/DEVELOPMENT.md) and [device testing guide](DEVICE_TESTING.md). Stock HiBy Books integration and ebook reading are out of scope.

## Validation and review notes

- [Host CI](.github/workflows/host-build.yml) adds or expands fixture-based checks for Audiobookshelf browsing, playback, transfer recovery, offline restart, and stream-to-download handoff; TIDAL offline views, queueing, lyrics, and quality changes; and the shared audio, artwork, and OTA helpers. The podcast smoke checks AAC playback and measures handoff continuity against the fixture audio. Physical playback and reboot resume require their own R1 checks.
- The fork-only source audit found no committed credentials. It did not inspect published firmware. The packer checks for the default seal-key file at packaging time, so build without a seal key in a clean checkout and verify the actual release artifact. Open review items also include nested `.env` ignore rules, SD directory containment for TIDAL downloads, and memory use for large bulk queues.
- Updating this document did not rerun the host suite, build firmware, or test on a device. See the development guide for the current release checks.
