# pc

See what this computer is doing, from the terminal. Written in C++23 with no libraries.

    pc                 live dashboard: charts, apps, disk, cleaning, projects, health
    pc ram             what is using memory
    pc disk [FOLDER]   what is using disk space
    pc clean           which caches can be cleared
    pc clean NAME...   clear them, after asking
    pc repos           git projects with work only on this computer
    pc health          updates, crashes, services, battery
    pc update          get the newest pc, build it and install it

In the dashboard, `1` to `5` or `Tab` switch pages, the bottom line lists the keys, and the mouse works.

## Build and install

    cmake -S . -B build -G Ninja
    cmake --build build
    cmake --install build --prefix ~/.local

This also installs Tab completion for bash (it needs the `bash-completion` package). Open a new
terminal, then `pc clean ` and Tab lists the caches on this computer.

After that, `pc update` does all of it: it gets new commits, builds in the same folder, and
replaces the installed `pc`. It never overwrites changes of your own in that folder.

Add `-DENABLE_SANITIZERS=ON` for a build that catches memory errors.

## What it can change

- `x` in the Live page asks an app to close (SIGTERM), after you confirm. It refuses anything
  outside systemd's app and background groups, and whatever `pc` itself runs in.
- Clean deletes only the folders listed in `caches()` in `src/disk.cpp`, after you confirm. It
  refuses if the app is open or if the folder is a link. Add an entry there to teach it a new cache.

Everything else only reads.

## Where things are

| File | Job |
| --- | --- |
| `src/canvas.cpp` | Drawing: bars, charts, treemap, and sending only what changed |
| `src/terminal.cpp` | Full-screen mode, keys, mouse |
| `src/system.cpp` | Processor, memory, network, battery, apps |
| `src/disk.cpp` | Folder scanner and cache cleaner |
| `src/repos.cpp`, `src/health.cpp` | Git projects, health checks |
| `src/update.cpp` | `pc update` |
| `src/views.cpp` | What each page looks like |
| `src/dashboard.cpp` | The live loop and keys |
| `completions/pc.bash` | Tab completion; asks `pc --complete` for the choices |
