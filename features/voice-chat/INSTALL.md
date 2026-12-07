# Installing voice chat

Native builds only.

1. Build: include `features/voice-chat/voice_chat.cmake` and call
   `voice_chat_attach(<game target> [<audio target>])`. The second argument is
   the target that compiles audio-core's sources when it is not the game target;
   both get `AUDIO_CORE_FEED_ENABLED=1`. A game that raises `AUDIO_MAX_FEEDS`
   (at least `VOICE_CHAT_PEERS_MAX`) defines it on both alike. Attach after
   steam-platform is added: with its SDK the Steam backend
   (`voice_backend_steam.h`) is compiled and linked, otherwise a stub whose open
   answers NULL.
2. Transport: on a coop session, give the link one extra lane after
   `coop_session_lanes()` (priority 0, weight `COOP_LANE_WEIGHT_EXTRA`,
   unreliable) and set `config.extra_lanes = 1`. Check at open that
   `net_link_max_unreliable(link)` is at least 1028.
3. Glue:

   ```c
   static void voice_send(void *ctx, uint8_t to, const void *data, uint32_t size) {
       net_link_peer_t peer = coop_session_peer(room.session, to);
       if (peer != NET_LINK_PEER_NONE)
           net_link_send(room.link, peer, VOICE_LANE, NET_LINK_SEND_UNRELIABLE | NET_LINK_SEND_NO_DELAY, data, size);
   }
   /* in the session's event handler, host and guest: */
   case COOP_EVENT_EXTRA: voice_chat_receive(room.voice, event->seat, event->data, event->size); break;
   ```

4. Lifecycle: open after `audio_init` (the host at room open with
   `relay = true`, `self = 0`; a guest at WELCOME with its seat as `self` and the
   host as `hub`); `peer_add` on each seat joined, `peer_remove` on each left;
   `voice_chat_update` every render frame; close before audio shuts down and
   before the backend is destroyed.
5. Each frame, feed positions through `voice_falloff_eval` into
   `voice_chat_peer_set_spatial`, and read `voice_chat_status` and
   `voice_chat_peer_status` for the HUD.

Removal: drop the attach call and the glue; audio-core without the flag is
unchanged.
