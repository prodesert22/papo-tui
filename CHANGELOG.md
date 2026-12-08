# Changelog

Versions follow `major.minor.patch`. This file summarizes each release;
full details are available in `releases/`.

## Unreleased

Upcoming changes are recorded in [Unreleased](releases/Unreleased.md).

## [1.0.3]

### Added

- Spoilers: files marked as spoilers or named `SPOILER_`, and text between
  `||` or after a `spoiler:` label, stay hidden until you show them, and leave
  the conversation or **Ocultar spoiler** hides them again. Space or a click
  marks the files you send, on a Papo server with spoiler support.

### Fixed

- A GIF link playing only when it was the last thing in the message.

1.0.3 also brings the fixes and changes of 1.0.2, whose packages were not
published.
See the [full 1.0.3 release notes](releases/v1.0.3.md).

## [1.0.2]

### Fixed

- A voice call ending or failing to connect because of a late message about
  an earlier call, on servers that identify each entry into a call.
- Shared screens briefly showing pieces of the screen watched before, or
  staying blank, on servers that report which screen each video slot carries.
- An open media viewer or audio closing by itself, pictures and avatars being
  downloaded again and the whole screen being redrawn, in the Debian and
  Fedora packages among others.

### Changed

- A deleted voice channel ends your call with a notice that says so, and the
  deletion of another voice channel no longer ends it.

See the [full 1.0.2 release notes](releases/v1.0.2.md).

## [1.0.1]

### Fixed

- Videos recorded with the phone held upright, or upside down, playing on
  their side in the media viewer.
- **[Renovar]** on the account screen disappearing, and ignoring clicks, while
  the program was reading data in the background.

See the [full 1.0.1 release notes](releases/v1.0.1.md).

## [1.0.0]

### Added

- Voice calls with microphone and audio toggles, Audio settings for devices,
  volumes and push-to-talk, a call view with a tile per member, and screen
  sharing from Linux and Windows, with the computer's sound on PipeWire.
- Hardware-accelerated video decoding, also for shared screens on Linux.
- Updates from inside the program: a daily check for a newer release and a
  download of the package for the installation, accepted only when signed
  with the project's key.
- Every server you were signed in to reopens as a tab; an unreachable one is
  marked offline and retried, and one server can be open with several accounts.
- Your profile, typing phrase and password on each server, the account's
  appearance settings, a light theme and an English interface.
- Server settings for administrators: overview, roles, channels and their
  categories, members, emojis, webhooks and the audit log.
- Ctrl+S sections for Shortcuts (every key can be changed), Accessibility
  (high contrast, no colors, screen reader mode, visual alerts), Updates,
  System and About.
- Audio attachments, SVG images, file cards with a download button, GIF search
  and GIF previews that play in place.
- Markdown formatting and terminal hyperlinks in messages, Discord's emoji
  names, and emoji pictures and `:` suggestions in topics, profiles and
  statuses.
- Ctrl+K to go to any conversation, Ctrl+J for message selection, F5 to
  reconnect, mouse text selection and copying, and Marcar como lido in the
  menus of channels, DMs and servers.
- Notification and call sounds, desktop notifications that open their
  conversation, and a Novas mensagens rule above unread messages.
- Termux package for Android 9 and newer, and a script for SHA256SUMS.

### Changed

- Sent and edited messages appear at once; more messages can be queued while
  one is being sent, and unconfirmed ones can be taken back.
- Drafts and replies survive closing the application, and recent conversations
  reopen where you left them.
- The notification center lists only mentions, replies and `@everyone`;
  conversations with news stand apart from mentions.
- A conversation is marked read only when its newest message is visible.
- Server, Canais/DMs and settings tabs look like tabs, the focused item has
  white text, and the window title shows unread news.
- Terminals without image graphics, such as the Linux console, run in Light
  mode with symbols their fonts can draw.

### Fixed

- Conversations staying unread on the server or showing unread dots after
  being read, and dots left by deleted messages.
- Realtime connections dropping after a minute on servers expecting PONG
  replies, and background tabs missing mentions after reconnecting.
- Images with transparency, rotated phone photos, large JPEGs, animated
  emoji stopping, and embed images that carry no thumbnail.
- Windows: startup in folders with accents, emoji shown as `?`, Ctrl+V
  attachments, slow scrolling with pictures and freezes when quitting.
- Linux packages decoding videos without the graphics card, Flatpak builds,
  and DEB packages on clean systems.

See the [full 1.0.0 release notes](releases/v1.0.0.md), which list every change
since 0.5.0.

## [0.5.0]

### Added

- Global shortcut help through Ctrl+/, with instant search by key combination,
  action or area, and contextual help through Ctrl+G/F1 for the focused area.
- Bordered, scrollable help tables with keyboard/mouse navigation, narrow-screen
  layouts and preserved drafts, focus and underlying panels.
- Channel notification preferences for all messages, mentions only or no
  notifications, plus m/M, Ctrl+Space and right-click channel menus.
- Timed channel mutes for 10/30 minutes, 1/4/12/24 hours or until reactivated,
  stored per account and instance.
- Playback during compatible video downloads, with timeline colors for played,
  downloaded and pending portions, and player volume retained between sessions.

### Changed

- Replace F2–F10 commands with Ctrl shortcuts for settings, search, pinned
  messages, members, notifications, attachments, emojis, account and message
  selection. Use Ctrl+Y for failed-send retry/server identification and Ctrl+W
  to close a selected DM; move footer shortcut listings into help.
- Scroll history from the editor with PageUp/PageDown and full pages with
  Shift+PageUp/PageDown when the terminal forwards the combination.
- Improve video/GIF cadence, Chafa/TTY and Light animation processing, and Kitty
  graphics throughput; enable compatible VA-API/D3D11VA video decoding in
  packaged builds with automatic CPU fallback.
- Isolate native and instrumented CI jobs, make test dependencies reproducible
  and report individual scenarios/build stages with an explicit Clang 18 analyzer.

### Fixed

- Keep video covers and playback for video attachments reported as generic files.
- Preserve image transfers when resizing interrupts terminal output.
- Delete words correctly with Ctrl+Backspace in legacy terminals; Ctrl+W remains
  available for word deletion in text fields.
- Avoid extra blank lines after width-filling text or trailing spaces, and remove
  gaps between enlarged emoji-only previews.
- Clear stale server activity indicators after conversations are read while
  retaining unread notification records in the notification center.
- Keep disconnection notices readable in compact footers and preserve history
  errors during background channel refreshes.

See the [full 0.5.0 release notes](releases/v0.5.0.md), including the shortcut
migration table and streaming-video limitations.

## [0.4.0]

### Added

- File attachments through F5 or the paperclip button, with native file dialogs,
  a terminal picker fallback, removable draft files and attachment-only messages.
- Ctrl+V support for copied local files, clipboard images and text, with private
  background preparation and attachment drafts preserved per conversation.
- F8 pinned-message browsing with scrolling, local author/text search, message
  details and permission-aware pin/unpin actions.
- F3 server message search with author, conversation, mention, link, date,
  attachment and ordering filters, searchable selectors and result pagination.
- Permission-aware channel visibility and message actions, live role membership
  updates, periodic permission refresh and role-colored member names.
- Server member drawer through 👤 or F10, with nickname/@username search,
  saved role/status grouping, avatars, presence and full profile previews.
- Member context menus through m or right-click, with DMs, block/unblock and
  permission-gated ban/unban and password-reset links.
- DM context menus through m or right-click to close a conversation.
- Terminal window titles showing the active channel or DM and server, with the
  total known unread mentions across connected instances when nonzero.

### Changed

- Keep notifications, pinned messages and search in their modal with an animated
  locating view until the requested message is ready; allow cancellation and
  explicit retries there.
- Locate older destinations with known message timestamps using bounded cursor
  reads instead of walking all intervening history pages.
- Label F9 consistently as notifications and show discovery shortcuts in the
  footer; use F3 for search, F5 for attachments and F10 for members, with hints
  that fit compact layouts.
- Use 🔍, 📌 (🖈 in text mode) and 👤 in the conversation header, with arrow-key
  navigation between controls, the history and the member drawer.
- Keep arrow navigation in the DM list after clicking a conversation, with a
  visible selection that preserves role colors. Context menus keep names visible.
- Restrict release runs to pushes changing CMakeLists.txt on main and require a
  version increase before tagging or packaging. Identify PR checks as CI and
  block release-mode builds in other event/branch contexts.
- Open the video player when pressing Enter on an embed cover instead of the
  cover image, and move between the images of a message with the left and right
  arrows while the image viewer is open.
- Expand installation prerequisites for Fedora, RHEL, Arch Linux and Windows.
  Replace CONTRIBUTING.md with BUILD.md covering compilation, tests and the
  Linux and Windows package recipes.

### Fixed

- Display user mentions in system notification previews as @username instead of
  raw @mention(<@uuid>) tokens, using each instance's user data.
- Center mention counts inside notification badges and remove the extra + suffix.
- Keep replies separate from adjacent messages in history grouping.
- Use ncurses 6.6 across Linux and Windows builds so rapid mouse drags preserve
  text selection and copying.
- Identify server-reported IP blocks during private instance authorization and
  distinguish other access refusals by authentication stage.

See the [full 0.4.0 release notes](releases/v0.4.0.md).

## [0.3.1]

- Run routine CI on pull requests to main, including version commits, and cancel
  superseded runs when the PR receives another commit.
- Publish releases automatically after an increased version is merged from the
  permanent dev branch, reusing validated native package artifacts.
- Keep source archives and SHA256SUMS, and reject conflicting tags or attempts
  to overwrite published releases.
- Use English filenames for the installation and usage guides, updating links
  and installed documentation paths.

See the [full 0.3.1 release notes](releases/v0.3.1.md).

## [0.3.0]

### Added

- F7 message navigation, attachment selection and context menus opened with
  `m` or a right-click, with direct reply/reaction shortcuts.
- Replies with author/excerpt previews, original-message lookup and navigation,
  highlighted targets and reply drafts preserved through manual retries.
- Editing your own messages, including the empty-editor Up shortcut, a dedicated
  edit buffer and attachment/custom-embed preservation; deletion with confirmation.
- Reaction toggles with highlighted own reactions and a two-column participant
  panel with independent scrolling, filtering and pagination.
- Notification search, channel/DM filters, searchable conversation selectors,
  explicit Name controls and precise newest/oldest ordering.
- Animated GIF/APNG/WebP server emojis in Normal mode; larger client emoji/catalog
  loading bounds and 48×48 emoji-only messages with wrapped, taller rows.
- Static video covers for visible attachments in Normal mode, reusing cached
  downloads when opening playback.
- Automatic opening of the first channel, non-selectable category separators
  and channel selection indicated by color without leading markers.
- Ctrl+Backspace word deletion and Shift+Enter access to voice-channel messages,
  retaining F4 and editor newline behavior.

### Improved and fixed

- Fix Windows Unicode input with a private ncurses console compatibility patch,
  preserving accented text, characters that overlap function-key codes and emojis.
- Reuse conversation measurement storage to prevent stack exhaustion when
  opening message history on Windows and other terminals with a small stack.
- Wait for editor text before asserting soft wraps and dragging selections in
  terminal tests, including slower sanitizer builds.
- Notification destinations retain the target across channel changes, closed
  DMs, older-history lookups, delayed media loading and terminal resizing.
- Recover notification authors and webhook names from available message metadata;
  preserve attribution across partial events without fetching inactive histories.
- Distinguish unread activity and mention counts with centered graphical badges,
  red text counters and correct spacing inside server tabs.
- Preserve uncovered history images, avatars and emojis behind context menus,
  mention/emoji selectors, notifications and reaction panels across renderers.
- Retire stale Kitty reaction placements without removing shared history images;
  keep navigation icons through partial redraws.
- Keep attached animations independent of static Light-mode emoji variants, and
  preserve reading anchors when enlarged emojis wrap, scroll or resize.
- Raise client download limits to 32 MiB per attached image, 16 MiB per avatar
  and 256 MiB per video, with a larger cached-file budget.
- Preserve drafts and operation ownership across context changes; distinguish
  lookup failures from missing messages and require explicit mutation retries.
- Expand contract fixtures, synthetic HTTP/WS integration, terminal interaction,
  graphics protocol, display-mode and keyboard encoding coverage.

See the [full 0.3.0 release notes](releases/v0.3.0.md).

## [0.2.0]

- Add Normal, Light and Ultralight application modes in the F2 settings modal.
  Light renders images and animated GIFs with colored Chafa characters and
  disables video; Ultralight shows media as text and skips media downloads.
- Use Chafa when a terminal has no supported graphics protocol, and preserve
  media colors in both direct-color and indexed-color terminals.
- Move media decoding and rendering to an on-demand helper process. The helper
  exits after idle time in Light mode; Ultralight avoids starting it entirely.
- Include GLib subprocess helpers in Windows packages so the media helper can start.
- Consolidate CI builds by native platform and architecture, reuse dependency
  caches and run independent builds concurrently with separate validation logs.
- Document known Windows Unicode input failures and an unresolved sanitizer
  terminal test failure in the release notes.

See the [full 0.2.0 release notes](releases/v0.2.0.md).

## [0.1.2]

- Insert new lines with Shift+Enter in supported terminals; Enter still sends
  messages and Ctrl+N remains available as a fallback.
- Preserve numeric keypad shortcuts and restore the terminal's previous
  keyboard mode on exit.

See the [full 0.1.2 release notes](releases/v0.1.2.md).

## [0.1.1]

- Emoji completion on `:` with filtered Unicode and server suggestions, saved
  usage ranking, labeled 32×32 picker previews and complete keyboard navigation.
- Keep uncovered chat images visible while the emoji picker is open.

See the [full 0.1.1 release notes](releases/v0.1.1.md).

## [0.1.0]

- Registration, sign-in, multiple instances and recovery of the last session
  through the system credential store.
- Channels, DMs and text conversations in voice channels, with real-time messages,
  drafts, presence, typing indicators, notifications and persistent read state.
- History paginated in both directions, preserving the reading position during
  scrolling, focus changes and resizing.
- Mentions, emojis, avatars, image galleries, animations, embeds and video.
- Shared media and avatar cache; fixes for focus, mouse handling, rendering and
  video playback in locales with a decimal comma. Videos scale proportionally
  to fit the player, including when resizing during paused playback.
- Preparation of Linux and Windows packages for x86_64 and ARM64, code
  reorganization, simpler documentation and CI with tests, static analysis and coverage.

See the [full 0.1.0 release notes](releases/v0.1.0.md).
