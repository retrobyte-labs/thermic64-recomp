/*
 * EU-only host patch symbols (eu/src/splitscreen_host.cpp).
 * Linked alongside upstream patches/syms.ld by eu/tools/build_patches_eu.py.
 */

pw64_split_enabled      = 0x8F002000;
pw64_player_switch      = 0x8F002004;
pw64_players_sync       = 0x8F002008;
pw64_active_player      = 0x8F00200C;
pw64_set_split_enabled  = 0x8F002010;
pw64_split_collision_mode = 0x8F002014;
pw64_split_pads         = 0x8F002018;

/* Phase 5: EU Online Multiplayer host bridges (eu/src/online_host.cpp) */
pw64_online_mode        = 0x8F002020;
pw64_online_status      = 0x8F002024;
pw64_online_host_start  = 0x8F002028;
pw64_online_join_start  = 0x8F00202C;
pw64_online_disconnect  = 0x8F002030;
pw64_online_get_code    = 0x8F002034;
pw64_online_get_error   = 0x8F002038;
pw64_online_get_relay   = 0x8F00203C;
pw64_online_get_env_join = 0x8F002040;
pw64_online_sync_lobby  = 0x8F002044;
pw64_online_send_state  = 0x8F002048;
pw64_online_recv_state  = 0x8F00204C;
pw64_online_send_event  = 0x8F002050;
pw64_online_poll_event  = 0x8F002054;
pw64_online_poll_key    = 0x8F002058;

/* Free play: go back to one player's context as it was after the start. */
pw64_player_keep        = 0x8F002060;
pw64_player_reset       = 0x8F002064;
