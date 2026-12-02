/*
 * ddb_misc_randomspot -- start broadcasts at a random position in DeaDBeeF
 *
 * Copyright (c) 2026 AriZone <github@arizone.eu>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * How it works
 * ------------
 * DeaDBeeF broadcasts every message to every plugin *before* the core acts
 * on it, so the plugin can see why a track is about to start:
 *
 *   DB_EV_PLAY_NUM (double-click, Enter), DB_EV_PREV, DB_EV_PLAY_CURRENT
 *   from stopped, DB_EV_PLAY_RANDOM, album jumps
 *       -> "from start" intent: the next DB_EV_SONGSTARTED is left alone.
 *
 *   DB_EV_NEXT, or no message at all (the streamer advanced at track end)
 *       -> when the toggle is on, DB_EV_SONGSTARTED seeks to a random spot.
 *
 * "Play random spot" picks a whole-file track itself and sends
 * DB_EV_PLAY_NUM followed immediately by DB_EV_SEEK, so both land in the
 * streamer queue back to back (no audible start of the track).
 *
 * The first track started after launch is never touched, so DeaDBeeF's
 * "resume last session" position wins.
 */

#define DDB_API_LEVEL 18
#define DDB_WARN_DEPRECATED 1

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <deadbeef/deadbeef.h>

#define RS_VERSION_MAJOR 0
#define RS_VERSION_MINOR 1

#define CONF_ENABLED "randomspot.enabled"
#define CONF_MARGIN  "randomspot.margin"
#define CONF_DEBUG   "randomspot.debug"
#define DEFAULT_MARGIN 60

/* how long a "from start" intent stays valid if no track starts */
#define INTENT_TTL_SEC 10

static DB_functions_t *deadbeef;
static DB_misc_t plugin;

static uintptr_t mtx;

/* protected by mtx */
static int intent_from_start;      /* next SONGSTARTED plays from start */
static time_t intent_deadline;     /* 0 = no expiry (startup / resume) */
static DB_playItem_t *forced_track;/* track already seeked by our action */

#define LOG(...) do { \
    if (deadbeef->conf_get_int (CONF_DEBUG, 1)) { \
        fprintf (stderr, "randomspot: " __VA_ARGS__); \
    } \
} while (0)

/* ---------------------------------------------------------------- helpers */

static int
rs_enabled (void) {
    return deadbeef->conf_get_int (CONF_ENABLED, 0) ? 1 : 0;
}

static float
rs_margin (void) {
    int m = deadbeef->conf_get_int (CONF_MARGIN, DEFAULT_MARGIN);
    return m < 0 ? 0.f : (float)m;
}

/* whole, unsplit file with enough length for a random spot? */
static int
rs_track_eligible (DB_playItem_t *it, float *range_out) {
    if (!it) {
        return 0;
    }
    if (deadbeef->pl_get_item_flags (it) & DDB_IS_SUBTRACK) {
        return 0; /* cue track or other multi-track container */
    }
    float dur = deadbeef->pl_get_item_duration (it);
    if (dur <= 0) {
        return 0; /* stream or unknown length */
    }
    float range = dur - rs_margin ();
    if (range <= 1.f) {
        return 0;
    }
    if (range_out) {
        *range_out = range;
    }
    return 1;
}

static uint32_t
rs_random_ms (float range_sec) {
    uint32_t range_ms = (uint32_t)(range_sec * 1000.f);
    return arc4random_uniform (range_ms + 1);
}

static void
rs_set_intent_from_start (int ttl) {
    deadbeef->mutex_lock (mtx);
    intent_from_start = 1;
    intent_deadline = ttl ? time (NULL) + INTENT_TTL_SEC : 0;
    deadbeef->mutex_unlock (mtx);
}

/* ---------------------------------------------------------------- actions */

static int action_toggle_cb (DB_plugin_action_t *act, ddb_action_context_t ctx);
static int action_play_cb (DB_plugin_action_t *act, ddb_action_context_t ctx);

static DB_plugin_action_t action_play = {
    .title = "Playback/Play random spot",
    .name = "randomspot_play",
    .flags = DB_ACTION_COMMON | DB_ACTION_ADD_MENU,
    .callback2 = action_play_cb,
    .next = NULL,
};

static DB_plugin_action_t action_toggle = {
    .title = "Playback/Random start position: Off",
    .name = "randomspot_toggle",
    .flags = DB_ACTION_COMMON | DB_ACTION_ADD_MENU,
    .callback2 = action_toggle_cb,
    .next = &action_play,
};

static const char *
rs_toggle_title (int on) {
    return on ? "Playback/Random start position: On"
              : "Playback/Random start position: Off";
}

/* refresh the menu label if it no longer matches the config */
static void
rs_sync_title (int notify) {
    const char *want = rs_toggle_title (rs_enabled ());
    if (action_toggle.title != want) {
        action_toggle.title = want;
        if (notify) {
            deadbeef->sendmessage (DB_EV_ACTIONSCHANGED, 0, 0, 0);
        }
    }
}

static int
action_toggle_cb (DB_plugin_action_t *act, ddb_action_context_t ctx) {
    int on = !rs_enabled ();
    deadbeef->conf_set_int (CONF_ENABLED, on);
    LOG ("random start position %s\n", on ? "ON" : "OFF");
    /* CONFIGCHANGED saves the config and makes message() refresh the label */
    deadbeef->sendmessage (DB_EV_CONFIGCHANGED, 0, 0, 0);
    return 0;
}

static int
action_play_cb (DB_plugin_action_t *act, ddb_action_context_t ctx) {
    ddb_playlist_t *plt = deadbeef->plt_get_curr ();
    if (!plt) {
        return 0;
    }

    /* reservoir-sample one eligible track in a single pass */
    DB_playItem_t *pick = NULL;
    int pick_idx = -1;
    float pick_range = 0;
    uint32_t seen = 0;

    int count = deadbeef->plt_get_item_count (plt, PL_MAIN);
    for (int i = 0; i < count; i++) {
        DB_playItem_t *it = deadbeef->plt_get_item_for_idx (plt, i, PL_MAIN);
        float range;
        if (rs_track_eligible (it, &range)) {
            seen++;
            if (arc4random_uniform (seen) == 0) {
                if (pick) {
                    deadbeef->pl_item_unref (pick);
                }
                pick = it;
                pick_idx = i;
                pick_range = range;
                it = NULL; /* keep the reference */
            }
        }
        if (it) {
            deadbeef->pl_item_unref (it);
        }
    }
    deadbeef->plt_unref (plt);

    if (!pick) {
        LOG ("play random spot: no eligible (whole-file) track in this playlist\n");
        return 0;
    }

    uint32_t ms = rs_random_ms (pick_range);

    deadbeef->mutex_lock (mtx);
    if (forced_track) {
        deadbeef->pl_item_unref (forced_track);
    }
    forced_track = pick; /* takes the reference */
    intent_from_start = 0;
    deadbeef->mutex_unlock (mtx);

    LOG ("play random spot: idx %d, seek to %u.%03u s\n",
         pick_idx, ms / 1000, ms % 1000);

    deadbeef->sendmessage (DB_EV_PLAY_NUM, 0, (uint32_t)pick_idx, 0);
    deadbeef->sendmessage (DB_EV_SEEK, 0, ms, 0);
    return 0;
}

static DB_plugin_action_t *
rs_get_actions (DB_playItem_t *it) {
    return &action_toggle;
}

/* ---------------------------------------------------------------- events */

static void
on_songstarted (ddb_event_track_t *ev) {
    DB_playItem_t *it = ev->track;
    if (!it) {
        return;
    }

    deadbeef->mutex_lock (mtx);
    int was_forced = 0;
    if (forced_track) {
        if (forced_track == it) {
            was_forced = 1;
        }
        deadbeef->pl_item_unref (forced_track);
        forced_track = NULL;
    }
    int from_start = intent_from_start;
    if (from_start && intent_deadline && time (NULL) > intent_deadline) {
        from_start = 0; /* stale intent (e.g. Play while paused) */
    }
    intent_from_start = 0;
    intent_deadline = 0;
    deadbeef->mutex_unlock (mtx);

    if (was_forced) {
        LOG ("songstarted: our own pick, already seeked\n");
        return;
    }
    if (from_start) {
        LOG ("songstarted: deliberate start, playing from the beginning\n");
        return;
    }
    if (!rs_enabled ()) {
        return;
    }

    float range;
    if (!rs_track_eligible (it, &range)) {
        LOG ("songstarted: not eligible (cue track, stream or too short)\n");
        return;
    }

    uint32_t ms = rs_random_ms (range);
    LOG ("songstarted: seek to %u.%03u s (of %.0f s)\n",
         ms / 1000, ms % 1000, deadbeef->pl_get_item_duration (it));
    deadbeef->sendmessage (DB_EV_SEEK, 0, ms, 0);
}

static int
rs_message (uint32_t id, uintptr_t ctx, uint32_t p1, uint32_t p2) {
    switch (id) {
    case DB_EV_PLAY_NUM: {
        deadbeef->mutex_lock (mtx);
        int ours = forced_track != NULL;
        deadbeef->mutex_unlock (mtx);
        if (!ours) {
            rs_set_intent_from_start (1);
        }
    } break;

    case DB_EV_PLAY_CURRENT: {
        /* only a real start; Play while paused just unpauses */
        DB_output_t *out = deadbeef->get_output ();
        if (out && out->state () == DDB_PLAYBACK_STATE_STOPPED) {
            rs_set_intent_from_start (1);
        }
    } break;

    case DB_EV_PREV:
    case DB_EV_PLAY_RANDOM:
    case DB_EV_PLAY_NEXT_ALBUM:
    case DB_EV_PLAY_PREV_ALBUM:
    case DB_EV_PLAY_RANDOM_ALBUM:
        rs_set_intent_from_start (1);
        break;

    case DB_EV_NEXT:
        /* nothing to do: Next behaves like the end of a track */
        break;

    case DB_EV_SONGSTARTED:
        on_songstarted ((ddb_event_track_t *)ctx);
        break;

    case DB_EV_CONFIGCHANGED:
        rs_sync_title (1);
        break;
    }
    return 0;
}

/* ---------------------------------------------------------------- plugin */

static int
rs_start (void) {
    mtx = deadbeef->mutex_create ();
    /* first track after launch keeps DeaDBeeF's resume position */
    intent_from_start = 1;
    intent_deadline = 0;
    rs_sync_title (0);
    return 0;
}

static int
rs_stop (void) {
    if (forced_track) {
        deadbeef->pl_item_unref (forced_track);
        forced_track = NULL;
    }
    if (mtx) {
        deadbeef->mutex_free (mtx);
        mtx = 0;
    }
    return 0;
}

static const char settings_dlg[] =
    "property \"Margin before track end (seconds)\" entry " CONF_MARGIN " 60;\n"
    "property \"Log decisions to the terminal\" checkbox " CONF_DEBUG " 1;\n";

static DB_misc_t plugin = {
    .plugin.api_vmajor = 1,
    .plugin.api_vminor = DDB_API_LEVEL,
    .plugin.type = DB_PLUGIN_MISC,
    .plugin.version_major = RS_VERSION_MAJOR,
    .plugin.version_minor = RS_VERSION_MINOR,
    .plugin.id = "randomspot",
    .plugin.name = "Random spot",
    .plugin.descr =
        "Starts broadcasts at a random position.\n\n"
        "Playback -> Random start position: when On, a track that starts "
        "because the previous one ended, or because of Next, is sought to a "
        "random spot between its start and its length minus the margin. "
        "DeaDBeeF's own Shuffle setting still picks the track. Double-click, "
        "Previous and Play from stopped always start at the beginning.\n\n"
        "Playback -> Play random spot: picks a random whole-file track in the "
        "current playlist and starts it at a random spot right away.\n\n"
        "Cue sheet tracks, streams and tracks shorter than the margin are "
        "left alone.",
    .plugin.copyright =
        "ddb_misc_randomspot\n"
        "Copyright (c) 2026 AriZone <github@arizone.eu>\n\n"
        "Permission to use, copy, modify, and distribute this software for any\n"
        "purpose with or without fee is hereby granted, provided that the above\n"
        "copyright notice and this permission notice appear in all copies.\n\n"
        "THE SOFTWARE IS PROVIDED \"AS IS\" AND THE AUTHOR DISCLAIMS ALL WARRANTIES\n"
        "WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF\n"
        "MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR\n"
        "ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES\n"
        "WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN\n"
        "ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF\n"
        "OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.\n",
    .plugin.website = "https://github.com/AriZone/ddb_misc_randomspot",
    .plugin.start = rs_start,
    .plugin.stop = rs_stop,
    .plugin.get_actions = rs_get_actions,
    .plugin.message = rs_message,
    .plugin.configdialog = settings_dlg,
};

DB_plugin_t *
ddb_misc_randomspot_load (DB_functions_t *api) {
    deadbeef = api;
    return DB_PLUGIN (&plugin);
}
