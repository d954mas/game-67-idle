# Native integration

Build the engine as a subdirectory, then add this directory and link neotolis_cinematic. Call nc_run after graphics initialization with space for a texture and render target. Use a new writable directory and one process per take. Preview requires an unchanged window size. Export uses a separate RGBA8 target. Closing the window cancels either mode. No game-recording, network, game pack or save is required.
