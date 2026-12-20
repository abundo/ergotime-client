# Changelog

All notable changes to the official ErgoTime desktop client are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/). Versions are tagged `v*` on GitHub. That tag builds the static binaries and attaches them to a GitHub release. The release page shows this file's section for that version.

## [Unreleased]

### Added

- Static Linux aarch64 release builds. GitHub Actions produces `ergotime-linux-aarch64` next to the amd64 Linux binary. Help → Check for updates installs that file on aarch64 Linux. `make static-container-aarch64` cross-compiles it from x86_64.

### Changed

- Changing the customer of a running report asks first. The comments then move onto the new customer's default project, and that project is the one stored on the report. Editing a report and choosing another customer does the same.
- A report conflict shows this computer and the server side by side. The fields that differ are bold. Use this under a column keeps that copy. Not now leaves the row flagged. A missing server copy is loaded before the dialog opens.
- `make release-static-container` stamps the version from `CMakeLists.txt` with no git suffix, so the binary uses `~/.ergotime2` without moving the git tag. `ERGOTIME_RELEASE=1` or `ERGOTIME_RELEASE=release` does the same for the other build targets.
- Not now leaves a report conflict flagged. A later sync does not push that row and does not replace it, including when the server still has an earlier stop. Use this under a column is what resolves it.

## [1.2.1] - 2026-12-09

### Added

- Help → Check for updates looks up the latest GitHub release. A release build does this on startup. A development build does not. The new file is installed only when it matches the release `SHA256SUMS`, and only if this copy can replace its own executable. Restart to update saves the running report and starts the new binary.

### Fixed

- Changing the customer of a running report moves that time onto the new customer. The server was keeping the interval on the customer it started on, and the client treated the change as a conflict. Choosing the customer in the main window does this as well. The edit dialog does too. The move is sent even when the comment is rewritten onto the new customer's projects.
- A second start that uses the same data directory stops and says ErgoTime is already running. Closing the window into the tray still holds that lock. A crash does not.
- When this computer and the server disagree on a report, a dialog shows both intervals. Keep this computer sends the local one. Use the server replaces the local one. Not now leaves the row flagged. The repair walk does not replace a flagged row before that choice. A dialog is not shown when the server still has an earlier minute of the same report.
- Saving a report no longer writes an older server sequence over a newer one, and it does not clear a conflict. A running report was being flagged again every minute after a successful sync.
- A longer stop, or a comment typed after the last accepted minute, is sent again. The client had written the old sequence back over the one the server returned, so the server kept that earlier minute and answered 409. The local stop and comment are stored with the sequence the server has now, including a row already flagged. The server's later stop is still a conflict.

## [1.2.0] - 2026-12-06

### Added

- Settings has an Appearance tab. Theme is the desktop scheme, light, or dark. Style is the desktop style or another Qt style such as Fusion. Font and size follow the desktop until changed. The log stays monospace and uses that size. The choice is saved in `config.json`.
- Shutting down, logging out, or suspending the computer saves the running report, including the comment on screen. When auto sync is on, the client then tries one sync and gives up after 3 seconds, so the computer is not held for a full network timeout. When auto sync is off, that exit does not wait. A sync that was already running is left alone.

### Fixed

- A tag build was stamped `1.2.0+<sha>.dirty` because the Qt cache and other untracked files lived in the checkout. The window title showed that string, and the client used `~/.ergotime2-dev`. A clean tag build is `1.2.0` and uses `~/.ergotime2`.
- One report the server rejects no longer blocks the rest of the sync. The other reports are sent on their own, and a pull still runs. A dropped connection does not do that: the push stops and the pull waits, so a request still in flight is not sent twice.
- A report changed on the server since this client last stored it is not written over. The server keeps its copy. Saving the report again sends the local copy. The same body sent again, after a lost reply, is accepted and does not become a second edit.
- A report whose project is no longer on this computer is left unpushed. It is not stored under another project's id, and it does not stop the other reports from syncing.
- Sync no longer asks the server to hide reports older than 180 days. A hidden row could be skipped, and a later local edit could put a deleted report back on the invoice. Reports already passed by the cursor are re-read a few pages at a time.
- Sync copies the server's start, stop, and comment onto a report when the push reply is for the copy that was sent. A later sync also re-reads reports this client already has. A clean local row whose times differ from that server row takes the server times. A row with a local edit still pushes and is not overwritten.
- Creating a report stores it for the signed-in user. New reports were saved as user 1, so they stayed off the monthly report when that account was not user 1.
- The Windows container build uses host tools from the static Linux Qt prefix when the desktop kit is not installed.
- Windows builds include `QDebug` where log lines are written, so `qInfo` compiles against Qt's lean headers.

### Changed

- Linux, Windows, and macOS build against Qt 6.12.1.
- Settings no longer shows the version. The main window title already includes it.
- GitHub release assets are named `ergotime-linux-amd64`, `ergotime-windows-amd64.exe`, and `ergotime-macos-aarch64`.

## [1.1.0] - 2026-11-25

### Fixed

- Sync while a report is running no longer rebuilds the comment table under an open editor. That rebuild logged `QAbstractItemView::commitData called with an editor that does not belong to this view`.
- Editing the running report keeps the saved customer, comments, and start on the timer. Deleting that report stops the timer instead of writing the row again on the next minute.
- Creating, editing, or stopping a report stores the start and stop on a minute boundary. The shortest report is one minute. A report that starts at 12:20 ends at 12:21:00. A shorter entry is stored as that one minute.
- Editing a report and choosing another customer keeps the comments. A comment stays on a project with the same name. Any other comment moves to that customer's default project.
- Creating a report starts on the customer and project selected in the main window. A report whose stored customer does not own its projects opens on the customer that does, so the comments are shown.
- The hour and minute buttons on a report no longer crash. A button that moves both start and stop keeps the length when the time crosses midnight.
- The Windows static build finds MinGW's plugin metadata (`qoffscreen.prl` beside `libqoffscreen.a`) and links Qt. The macOS build stays stripped and unpacked, because current UPX refuses Mach-O.
- A batch create is marked synced only when its client_uuid matches. An empty id no longer claims another report's server row.
- A date stored without a timezone is read as UTC, the same as values written with a Z suffix.
- Catalog sync removes customers and projects the server no longer returns. A report line on a removed project keeps its text on a project that remains, so the time entry can still be pushed.

### Changed

- Clear log in the log pane is a button. Clicking it empties the pane.
- Clicking a project comment opens the editor.
- Group box titles sit on the frame outline, with the line broken around the title.
- Creating or editing a report refuses a length of 24 hours or more. The start and stop stay as entered, and Save explains why it did not store the report.
- Changing the date on Started, or the start or stop date while editing a report, asks whether that was intended. The time can still be changed directly. Creating a report still edits the date without asking.
- A report is a customer and a time range. The comment area is a table of that customer's projects. The default project is preselected. Comments on several projects share the one interval. Comments on a single project keep the whole interval on that project.
- Sync protocol is 3. Protocol 2 servers are refused. A report's start and stop are whole minutes, and a closed report is at least one minute.

### Added

- While time is running, the report is written to the local database once a minute. The first write creates it. Each later minute updates that same report, including comments typed since the previous write. With auto sync on, that save is sent to the server. Minutes already stored remain after a crash. The minute still in progress is stored when tracking stops.
- A log pane under the reports shows the last 500 lines. Each line is the time in ISO-8601, the level, and the message. The divider can be dragged. Autoscroll keeps the latest line in view, and Clear log empties the pane.
- The sync status line and the status bar are gone. That sync text is written to the log instead.
- The main window, settings dialog, and report dialog are Qt Designer forms in `src/ui`. Open those files in Qt Designer to change the layout.
- The window title, tray tooltip, About dialog, and settings show the version. A clean build of the matching `vX.Y.Z` tag shows `X.Y.Z` and keeps using `~/.ergotime2`. Any other build appends `+` and the git SHA-1, and that suffix stores settings and the database in `~/.ergotime2-dev`.
- The time-tracking panel has a Started date and time. It follows the clock until edited. Start uses that time, and the field stays editable while the entry is running. A time in the future is refused.
- A divider between the customer side and the comment can be dragged. Its position is saved when the program exits.
- Static release binaries are stripped. Linux and Windows are packed with UPX, so the download stays an executable. macOS is left unpacked.
- Sync refuses to pull or push unless `/healthz` advertises sync protocol 3. A missing number or any other number stops the sync before catalog or report changes, with a message naming the protocol this client speaks.
- Linux idle detection through Wayland `ext-idle-notifier-v1` (KWin, Sway, Hyprland, niri, labwc, river). The client tries this before GNOME Mutter `IdleMonitor` and `org.freedesktop.ScreenSaver`. Version 2 of the protocol uses input idle, so a video idle inhibitor does not keep a running report open.

## [1.0.0] - 2026-11-09

First release of the C++ client as the official desktop client. It replaces the Go client and the older Python/PyQt5 client. Local data stays in `~/.ergotime2` (`config.json` and `ergotime.db`), and the HTTP sync protocol is unchanged.

### Added

- Qt 6.12 Widgets interface: customer and project lists (five most recently used customers pinned), start and stop, a comment on the running report, hide-to-tray, and a tray menu that starts a project.
- Local reports for the selected day, with create, edit, and delete.
- SQLite through Qt Sql (`QSQLITE`), including the SQLite driver inside the static build.
- Catalog sync and report sync: batch push, per-report fallback, sequence pull, and a local-wins conflict flag.
- Settings dialog written back to the shared `config.json`.
- Idle detection on Linux through GNOME Mutter `IdleMonitor`, then `org.freedesktop.ScreenSaver`. Idle detection on Windows through `GetLastInputInfo`.
- Static release builds for Linux x86_64, Windows x86_64, and macOS Apple Silicon. Qt is linked in. The display stack stays shared (X11, OpenGL, fonts, D-Bus, and OpenSSL on Linux; Windows system DLLs such as `USER32` and `OPENGL32`; Cocoa and SecureTransport on macOS).
- GitHub Actions workflow that builds those three binaries on every push to `main` and on every `v*` tag. A tag also publishes a GitHub release.

### Changed

- The UI is C++ against Qt 6.12, instead of Go and miqt against Qt 6.8.
- Linux, Windows, and macOS use the same Qt release, 6.12.0. The Windows binary is cross-compiled with MinGW from the 6.12.0 qtbase sources. It no longer comes from the miqt MXE Qt 6.8 image.
- The local database goes through Qt Sql instead of `modernc.org/sqlite`.

### Removed

- The Wayland `ext-idle-notifier-v1` idle backend. On a desktop where neither D-Bus probe succeeds, idle time stays at zero and the idle timeout does not stop a running report.
- The optional X11 XScreenSaver idle backend.
- Android, iOS, and WebAssembly builds. macOS idle detection is not implemented in this release, so idle time stays at zero there.
