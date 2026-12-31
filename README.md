# pc

See what this computer is doing, from the terminal. Written in C++23 with no libraries.

    pc                 live dashboard: charts, apps, disk, cleaning, projects, health
    pc ram             what is using memory
    pc disk [FOLDER]   what is using disk space
    pc clean           which caches can be cleared
    pc clean NAME...   clear them, after asking
    pc leftovers       apps installed twice, and data that removed apps left behind
    pc leftovers NAME  move that data to the trash, after asking
    pc repos           git projects with work only on this computer
    pc health          updates, crashes, services, battery
    pc history [WHEN]  the last hour, day or week, if pc was recording
    pc watch on|off    record in the background, and warn about trouble
    pc tmux            memory, processor and battery, for tmux's status bar
    pc update          get the newest pc, build it and install it

In the dashboard, `1` to `6` or `Tab` switch pages, the bottom line lists the keys, and the mouse works.
Point at a day in the Repos page's calendar to see how many commits you made.

The Live page shows the processor, memory, graphics chip, disk and network, and what each app
takes of them; `s` changes the order. The top line has the fan, the power the laptop is using and
the battery. Some things are not readable without admin rights, so:

- "system services" shows `?` for graphics and disk. That includes the desktop itself (KWin).
- Graphics work on Intel (i915) and AMD (not tested yet). With other drivers that part is left out.
- On Intel, the graphics percentage is how much of the time the chip was awake.

## Build and install

    cmake -S . -B build -G Ninja
    cmake --build build
    cmake --install build --prefix ~/.local

This also installs Tab completion for bash (it needs the `bash-completion` package). Open a new
terminal, then `pc clean ` and Tab lists the caches on this computer.

After that, `pc update` does all of it: it gets new commits, builds in the same folder, and
replaces the installed `pc`. It never overwrites changes of your own in that folder.

Add `-DENABLE_SANITIZERS=ON` for a build that catches memory errors.

## In tmux's status bar

Add this to `tmux.conf`. It uses the bar's own colours, and turns red when memory is nearly
full, when programs have been waiting for the processor for a minute, or when the battery is
almost empty.

    if -F "#{m:*bin/pc tmux*,#{status-right}}" "" {
      set -g status-interval 5
      set -g status-right-length 120
      set -ag status-right " #(~/.local/bin/pc tmux)"
    }

## Recording in the background

`pc watch on` starts a small service that writes down one line a minute: memory, processor,
battery, temperature, and the largest and busiest apps. The History page and `pc history` show it;
point at a moment to see which apps were running then. It also sends a notification, at most once
an hour for the same thing, when

- memory stays 90% full for half a minute,
- the processor stays at 95°C or more for a minute, or
- on battery, one app uses a tenth of the processor or more for ten minutes.

It keeps 30 days, about half a megabyte each, in `~/.local/state/pc`. Only you can read them, and
they never leave this computer. `pc watch` says whether it is on, and `pc watch off` stops it and
keeps what was recorded. After `pc update` it restarts itself with the new version.

## What it can change

- `x` in the Live page asks an app to close (SIGTERM), after you confirm with `y`. For a frozen
  app, `f` stops it at once instead (SIGKILL), and nothing is saved. Both refuse anything outside
  systemd's app and background groups, and whatever `pc` itself runs in.
- Clean deletes only the folders listed in `caches()` in `src/disk.cpp`, after you confirm. It
  refuses if the app is open or if the folder is a link. Add an entry there to teach it a new cache.
- Leftovers moves folders to the trash, after you confirm. It refuses if a program is using them
  or if a link is involved. It knows system apps by the list `known_apps()` in `src/leftovers.cpp`.
- `pc watch on` adds `~/.config/systemd/user/pc-watch.service`, which starts when you log in, and
  `pc watch off` removes it. It deletes its own recordings after 30 days.
- Update replaces the installed `pc`.

Everything else only reads.

## Where things are

| File | Job |
| --- | --- |
| `src/canvas.cpp` | Drawing: bars, charts, treemap, and sending only what changed |
| `src/terminal.cpp` | Full-screen mode, keys, mouse |
| `src/system.cpp` | Processor, memory, graphics, disk activity, network, fan, battery, apps |
| `src/disk.cpp` | Folder scanner and cache cleaner |
| `src/leftovers.cpp` | Duplicate apps and what removed ones left |
| `src/history.cpp` | The recordings: writing, reading, forgetting |
| `src/watch.cpp` | `pc watch`: the recorder and its warnings |
| `src/tmux.cpp` | The line for tmux |
| `src/repos.cpp`, `src/health.cpp` | Git projects, health checks |
| `src/update.cpp` | `pc update` |
| `src/views.cpp` | What each page looks like |
| `src/dashboard.cpp` | The live loop and keys |
| `completions/pc.bash` | Tab completion; asks `pc --complete` for the choices |
