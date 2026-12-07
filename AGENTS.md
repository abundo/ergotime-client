## Design before features

A feature must fit the architecture: in the layer that owns it, through the
existing seams (domain, store, sync, tracker, idle, dialogs, the main window),
keeping the invariants below. If it can't be added that way without a workaround
(a special case in a layer that shouldn't know about it, duplicated logic, state
kept beside the store), don't build the workaround. Stop, before writing code or
as soon as it shows up, and tell the maintainer: what doesn't fit and why, the
refactor you'd recommend and its rough size, and any smaller part of the feature
that fits cleanly now. Go on only once they've chosen.

## Layers

`main` wires settings, the store, the sync engine, the tracker, the update
client, and the window. Each layer talks only to the one under it.

- `domain` is the shared types: customer, project, report, report line, times.
- `store` is the only SQLite access. Schema matches the Go client so a release
  build can share `~/.ergotime2/ergotime.db`. A version string with a git SHA-1
  uses `~/.ergotime2-dev`.
- `sync` (`Engine`) is the only HTTP to the ErgoTime server. It pushes pending
  ops, pulls by `seq`, re-reads reports it already has, and pulls the catalog.
- `update` (`UpdateClient`) is the only HTTP to GitHub. A release build may
  replace itself from the `vX.Y.Z` assets after `SHA256SUMS` matches. It does
  not open the store or the sync protocol.
- `tracker` starts and stops the running report and applies the idle timeout.
  `idle` is the platform probe and returns milliseconds, nothing else.
- `dialogs` and `mainwindow` draw the Qt widgets defined in `src/ui` and call
  the store, engine, tracker, and update client. They do not open SQL or HTTP
  themselves.
  Layout lives in the Designer forms. Behavior stays in the C++ files.

## Invariants

- Sync speaks protocol 3 only. A server that does not advertise `protocol` 3 on
  `/healthz` is refused.
- A report is one customer and one time interval. Project notes are lines on
  that interval. Several lines share the interval. Do not split the interval
  across projects.
- Start and stop fall on a minute (seconds 0). A closed report is at least one
  minute. Stop is that later minute, so 12:20 for one minute is 12:20:00–12:21:00.
- Times on the wire are UTC RFC3339 with whole seconds.
- One process owns a data directory. A second start is told ErgoTime is
  already running and exits. A crash does not leave that lock held.
- A conflict keeps the local report and a copy of the server report. The user
  chooses which one to keep. Until then the local row is not pushed and is not
  replaced. A save does not move the stored sequence backwards.
- A clean local report takes the server's start, stop, comment, and lines when
  those differ, including when `seq` is unchanged. The push reply is copied
  onto the local row only when that row was not saved again during the push.
- Catalog sync deletes customers and projects the server no longer returns.
  A report line on a removed project is folded onto a project that remains.
- `comment` is an empty string when there is no text. SQLite rejects NULL.
- Idle on Linux tries Wayland `ext-idle-notifier-v1`, then Mutter
  `IdleMonitor`, then `org.freedesktop.ScreenSaver`. Windows uses
  `GetLastInputInfo`. Other platforms stay at zero. A missing probe does not
  invent idle time.
- Qt is 6.12 on every platform. Do not pin a different minor for one target.
- The tree stays GPLv3.
