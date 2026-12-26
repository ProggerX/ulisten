#include "mpris.h"

#include <dbus/dbus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MPRIS_PATH "/org/mpris/MediaPlayer2"
#define MPRIS_BUS_NAME "org.mpris.MediaPlayer2.ulisten"
#define MPRIS_ROOT_IFACE "org.mpris.MediaPlayer2"
#define MPRIS_PLAYER_IFACE "org.mpris.MediaPlayer2.Player"

typedef struct {
    int valid;
    char *status;
    char *loop_status;
    bool has_track;
    int64_t track_id;
    char *title;
    char *artist;
    char *url;
    char *art_url;
    int64_t duration_us;
    bool can_play;
    bool can_pause;
    bool can_go_next;
    bool can_go_previous;
    bool can_seek;
    double volume;
} MprisCache;

struct Mpris {
    DBusConnection *conn;
    int fd;
    MprisOps ops;
    MprisCache cache;
};

static char *xstrdup0(const char *s)
{
    char *p = strdup(s ? s : "");
    if (!p)
        abort();
    return p;
}

static int str_diff(const char *a, const char *b)
{
    if (!a)
        a = "";
    if (!b)
        b = "";
    return strcmp(a, b) != 0;
}

static void cache_clear(Mpris *m)
{
    free(m->cache.status);
    free(m->cache.loop_status);
    free(m->cache.title);
    free(m->cache.artist);
    free(m->cache.url);
    free(m->cache.art_url);
    memset(&m->cache, 0, sizeof(m->cache));
}

static void get_state(Mpris *m, MprisState *st)
{
    memset(st, 0, sizeof(*st));
    st->playback_status = "Stopped";
    st->loop_status = "None";
    st->duration_us = -1;
    st->volume = 1.0;
    if (m->ops.get_state)
        m->ops.get_state(m->ops.userdata, st);
    if (!st->playback_status)
        st->playback_status = "Stopped";
    if (!st->loop_status)
        st->loop_status = "None";
}

static void track_id_path(int64_t id, char *buf, size_t n)
{
    snprintf(buf, n, "/org/ulisten/track/t%lld", (long long)id);
}

/* --- message building helpers --- */

static void put_str(DBusMessageIter *dict, const char *key, const char *val)
{
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var);
    const char *s = val ? val : "";
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &s);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void put_bool(DBusMessageIter *dict, const char *key, bool val)
{
    DBusMessageIter entry, var;
    dbus_bool_t b = val ? TRUE : FALSE;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &b);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void put_double(DBusMessageIter *dict, const char *key, double val)
{
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "d", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_DOUBLE, &val);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void put_int64(DBusMessageIter *dict, const char *key, int64_t val)
{
    DBusMessageIter entry, var;
    dbus_int64_t v = (dbus_int64_t)val;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "x", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_INT64, &v);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void put_objpath(DBusMessageIter *dict, const char *key, const char *path)
{
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "o", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_OBJECT_PATH, &path);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void put_strv(DBusMessageIter *dict, const char *key,
                     const char *const *vals, int n)
{
    DBusMessageIter entry, var, arr;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "as", &var);
    dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, "s", &arr);
    for (int i = 0; i < n; i++) {
        const char *s = vals[i];
        dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &s);
    }
    dbus_message_iter_close_container(&var, &arr);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void append_metadata(DBusMessageIter *var, const MprisState *st)
{
    DBusMessageIter arr;
    dbus_message_iter_open_container(var, DBUS_TYPE_ARRAY, "{sv}", &arr);
    if (st->has_track) {
        char path[64];
        track_id_path(st->track_id, path, sizeof(path));
        put_objpath(&arr, "mpris:trackid", path);
        if (st->duration_us >= 0)
            put_int64(&arr, "mpris:length", st->duration_us);
        if (st->title)
            put_str(&arr, "xesam:title", st->title);
        if (st->artist && st->artist[0]) {
            const char *artists[1] = { st->artist };
            put_strv(&arr, "xesam:artist", artists, 1);
        }
        if (st->url)
            put_str(&arr, "xesam:url", st->url);
        if (st->art_url && st->art_url[0])
            put_str(&arr, "mpris:artUrl", st->art_url);
    }
    dbus_message_iter_close_container(var, &arr);
}

static const char *prop_signature(const char *iface, const char *prop)
{
    if (strcmp(iface, MPRIS_ROOT_IFACE) == 0) {
        if (strcmp(prop, "Identity") == 0 || strcmp(prop, "DesktopEntry") == 0)
            return "s";
        if (strcmp(prop, "CanQuit") == 0 || strcmp(prop, "CanRaise") == 0 ||
            strcmp(prop, "HasTrackList") == 0)
            return "b";
        if (strcmp(prop, "SupportedUriSchemes") == 0 ||
            strcmp(prop, "SupportedMimeTypes") == 0)
            return "as";
        return NULL;
    }
    if (strcmp(iface, MPRIS_PLAYER_IFACE) == 0) {
        if (strcmp(prop, "PlaybackStatus") == 0 ||
            strcmp(prop, "LoopStatus") == 0)
            return "s";
        if (strcmp(prop, "Rate") == 0 || strcmp(prop, "Volume") == 0 ||
            strcmp(prop, "MinimumRate") == 0 || strcmp(prop, "MaximumRate") == 0)
            return "d";
        if (strcmp(prop, "Position") == 0)
            return "x";
        if (strcmp(prop, "Metadata") == 0)
            return "a{sv}";
        if (strcmp(prop, "Shuffle") == 0 || strcmp(prop, "CanGoNext") == 0 ||
            strcmp(prop, "CanGoPrevious") == 0 || strcmp(prop, "CanPlay") == 0 ||
            strcmp(prop, "CanPause") == 0 || strcmp(prop, "CanSeek") == 0 ||
            strcmp(prop, "CanControl") == 0)
            return "b";
        return NULL;
    }
    return NULL;
}

static void append_prop_value(DBusMessageIter *var, const char *iface,
                              const char *prop, const MprisState *st)
{
    if (strcmp(iface, MPRIS_ROOT_IFACE) == 0) {
        if (strcmp(prop, "Identity") == 0) {
            const char *s = "ulisten";
            dbus_message_iter_append_basic(var, DBUS_TYPE_STRING, &s);
        } else if (strcmp(prop, "DesktopEntry") == 0) {
            const char *s = "ulisten";
            dbus_message_iter_append_basic(var, DBUS_TYPE_STRING, &s);
        } else if (strcmp(prop, "CanQuit") == 0) {
            dbus_bool_t b = TRUE;
            dbus_message_iter_append_basic(var, DBUS_TYPE_BOOLEAN, &b);
        } else if (strcmp(prop, "HasTrackList") == 0) {
            dbus_bool_t b = FALSE;
            dbus_message_iter_append_basic(var, DBUS_TYPE_BOOLEAN, &b);
        } else if (strcmp(prop, "CanRaise") == 0) {
            dbus_bool_t b = FALSE;
            dbus_message_iter_append_basic(var, DBUS_TYPE_BOOLEAN, &b);
        } else if (strcmp(prop, "SupportedUriSchemes") == 0) {
            static const char *const schemes[] = { "file", "http", "https", "rtsp" };
            DBusMessageIter arr;
            dbus_message_iter_open_container(var, DBUS_TYPE_ARRAY, "s", &arr);
            for (size_t i = 0; i < sizeof(schemes) / sizeof(schemes[0]); i++)
                dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &schemes[i]);
            dbus_message_iter_close_container(var, &arr);
        } else if (strcmp(prop, "SupportedMimeTypes") == 0) {
            static const char *const mimes[] = {
                "audio/mpeg", "audio/flac", "audio/ogg", "audio/x-mpegurl",
                "application/vnd.apple.mpegurl"
            };
            DBusMessageIter arr;
            dbus_message_iter_open_container(var, DBUS_TYPE_ARRAY, "s", &arr);
            for (size_t i = 0; i < sizeof(mimes) / sizeof(mimes[0]); i++)
                dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &mimes[i]);
            dbus_message_iter_close_container(var, &arr);
        }
        return;
    }

    if (strcmp(prop, "PlaybackStatus") == 0) {
        const char *s = st->playback_status;
        dbus_message_iter_append_basic(var, DBUS_TYPE_STRING, &s);
    } else if (strcmp(prop, "LoopStatus") == 0) {
        const char *s = st->loop_status ? st->loop_status : "None";
        dbus_message_iter_append_basic(var, DBUS_TYPE_STRING, &s);
    } else if (strcmp(prop, "Rate") == 0 || strcmp(prop, "MinimumRate") == 0 ||
               strcmp(prop, "MaximumRate") == 0) {
        double d = 1.0;
        dbus_message_iter_append_basic(var, DBUS_TYPE_DOUBLE, &d);
    } else if (strcmp(prop, "Volume") == 0) {
        double d = st->volume;
        dbus_message_iter_append_basic(var, DBUS_TYPE_DOUBLE, &d);
    } else if (strcmp(prop, "Position") == 0) {
        dbus_int64_t v = (dbus_int64_t)st->position_us;
        dbus_message_iter_append_basic(var, DBUS_TYPE_INT64, &v);
    } else if (strcmp(prop, "Metadata") == 0) {
        append_metadata(var, st);
    } else if (strcmp(prop, "Shuffle") == 0) {
        dbus_bool_t b = FALSE;
        dbus_message_iter_append_basic(var, DBUS_TYPE_BOOLEAN, &b);
    } else if (strcmp(prop, "CanControl") == 0) {
        dbus_bool_t b = TRUE;
        dbus_message_iter_append_basic(var, DBUS_TYPE_BOOLEAN, &b);
    } else if (strcmp(prop, "CanGoNext") == 0) {
        dbus_bool_t b = st->can_go_next;
        dbus_message_iter_append_basic(var, DBUS_TYPE_BOOLEAN, &b);
    } else if (strcmp(prop, "CanGoPrevious") == 0) {
        dbus_bool_t b = st->can_go_previous;
        dbus_message_iter_append_basic(var, DBUS_TYPE_BOOLEAN, &b);
    } else if (strcmp(prop, "CanPlay") == 0) {
        dbus_bool_t b = st->can_play;
        dbus_message_iter_append_basic(var, DBUS_TYPE_BOOLEAN, &b);
    } else if (strcmp(prop, "CanPause") == 0) {
        dbus_bool_t b = st->can_pause;
        dbus_message_iter_append_basic(var, DBUS_TYPE_BOOLEAN, &b);
    } else if (strcmp(prop, "CanSeek") == 0) {
        dbus_bool_t b = st->can_seek;
        dbus_message_iter_append_basic(var, DBUS_TYPE_BOOLEAN, &b);
    }
}

static const char introspection_xml[] =
    "<node>"
    " <interface name=\"org.mpris.MediaPlayer2\">"
    "  <method name=\"Raise\"/>"
    "  <method name=\"Quit\"/>"
    "  <property name=\"CanQuit\" type=\"b\" access=\"read\"/>"
    "  <property name=\"CanRaise\" type=\"b\" access=\"read\"/>"
    "  <property name=\"HasTrackList\" type=\"b\" access=\"read\"/>"
    "  <property name=\"Identity\" type=\"s\" access=\"read\"/>"
    "  <property name=\"DesktopEntry\" type=\"s\" access=\"read\"/>"
    "  <property name=\"SupportedUriSchemes\" type=\"as\" access=\"read\"/>"
    "  <property name=\"SupportedMimeTypes\" type=\"as\" access=\"read\"/>"
    " </interface>"
    " <interface name=\"org.mpris.MediaPlayer2.Player\">"
    "  <method name=\"Next\"/>"
    "  <method name=\"Previous\"/>"
    "  <method name=\"Pause\"/>"
    "  <method name=\"PlayPause\"/>"
    "  <method name=\"Stop\"/>"
    "  <method name=\"Play\"/>"
    "  <method name=\"Seek\"><arg name=\"Offset\" type=\"x\" direction=\"in\"/></method>"
    "  <method name=\"SetPosition\">"
    "   <arg name=\"TrackId\" type=\"o\" direction=\"in\"/>"
    "   <arg name=\"Position\" type=\"x\" direction=\"in\"/>"
    "  </method>"
    "  <method name=\"OpenUri\"><arg name=\"Uri\" type=\"s\" direction=\"in\"/></method>"
    "  <signal name=\"Seeked\"><arg name=\"Position\" type=\"x\"/></signal>"
    "  <property name=\"PlaybackStatus\" type=\"s\" access=\"read\"/>"
    "  <property name=\"LoopStatus\" type=\"s\" access=\"readwrite\"/>"
    "  <property name=\"Rate\" type=\"d\" access=\"readwrite\"/>"
    "  <property name=\"Shuffle\" type=\"b\" access=\"readwrite\"/>"
    "  <property name=\"Metadata\" type=\"a{sv}\" access=\"read\"/>"
    "  <property name=\"Volume\" type=\"d\" access=\"readwrite\"/>"
    "  <property name=\"Position\" type=\"x\" access=\"read\"/>"
    "  <property name=\"MinimumRate\" type=\"d\" access=\"read\"/>"
    "  <property name=\"MaximumRate\" type=\"d\" access=\"read\"/>"
    "  <property name=\"CanGoNext\" type=\"b\" access=\"read\"/>"
    "  <property name=\"CanGoPrevious\" type=\"b\" access=\"read\"/>"
    "  <property name=\"CanPlay\" type=\"b\" access=\"read\"/>"
    "  <property name=\"CanPause\" type=\"b\" access=\"read\"/>"
    "  <property name=\"CanSeek\" type=\"b\" access=\"read\"/>"
    "  <property name=\"CanControl\" type=\"b\" access=\"read\"/>"
    " </interface>"
    "</node>";

static const char *const root_props[] = {
    "Identity", "CanQuit", "CanRaise", "HasTrackList", "DesktopEntry",
    "SupportedUriSchemes", "SupportedMimeTypes"
};

static const char *const player_props[] = {
    "PlaybackStatus", "LoopStatus", "Rate", "Shuffle", "Metadata", "Volume",
    "Position", "MinimumRate", "MaximumRate", "CanGoNext", "CanGoPrevious",
    "CanPlay", "CanPause", "CanSeek", "CanControl"
};

static void send_reply(Mpris *m, DBusMessage *reply)
{
    if (!reply)
        return;
    dbus_connection_send(m->conn, reply, NULL);
    dbus_message_unref(reply);
}

static void send_error(Mpris *m, DBusMessage *msg, const char *name, const char *text)
{
    DBusMessage *reply = dbus_message_new_error(msg, name, text);
    send_reply(m, reply);
}

static void handle_properties_get(Mpris *m, DBusMessage *msg)
{
    const char *iface = NULL, *prop = NULL;
    DBusMessageIter it;
    dbus_message_iter_init(msg, &it);
    if (dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING)
        goto bad;
    dbus_message_iter_get_basic(&it, &iface);
    if (!dbus_message_iter_next(&it) || dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING)
        goto bad;
    dbus_message_iter_get_basic(&it, &prop);

    const char *sig = prop_signature(iface, prop);
    if (!sig) {
        send_error(m, msg, "org.freedesktop.DBus.Error.UnknownProperty",
                   "Unknown property");
        return;
    }
    MprisState st;
    get_state(m, &st);
    DBusMessage *reply = dbus_message_new_method_return(msg);
    DBusMessageIter out, var;
    dbus_message_iter_init_append(reply, &out);
    dbus_message_iter_open_container(&out, DBUS_TYPE_VARIANT, sig, &var);
    append_prop_value(&var, iface, prop, &st);
    dbus_message_iter_close_container(&out, &var);
    send_reply(m, reply);
    return;
bad:
    send_error(m, msg, DBUS_ERROR_INVALID_ARGS, "Expected interface and property names");
}

static void handle_properties_get_all(Mpris *m, DBusMessage *msg)
{
    const char *iface = NULL;
    DBusMessageIter it;
    dbus_message_iter_init(msg, &it);
    if (dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING) {
        send_error(m, msg, DBUS_ERROR_INVALID_ARGS, "Expected interface name");
        return;
    }
    dbus_message_iter_get_basic(&it, &iface);
    int is_root = strcmp(iface, MPRIS_ROOT_IFACE) == 0;
    int is_player = strcmp(iface, MPRIS_PLAYER_IFACE) == 0;
    if (!is_root && !is_player) {
        send_error(m, msg, "org.freedesktop.DBus.Error.UnknownInterface",
                   "Unknown interface");
        return;
    }
    MprisState st;
    get_state(m, &st);
    const char *const *props = is_root ? root_props : player_props;
    size_t nprops = is_root ? sizeof(root_props) / sizeof(root_props[0])
                            : sizeof(player_props) / sizeof(player_props[0]);

    DBusMessage *reply = dbus_message_new_method_return(msg);
    DBusMessageIter out, dict;
    dbus_message_iter_init_append(reply, &out);
    dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY, "{sv}", &dict);
    for (size_t i = 0; i < nprops; i++) {
        const char *prop = props[i];
        const char *sig = prop_signature(iface, prop);
        if (!sig)
            continue;
        DBusMessageIter entry, var;
        dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &prop);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, sig, &var);
        append_prop_value(&var, iface, prop, &st);
        dbus_message_iter_close_container(&entry, &var);
        dbus_message_iter_close_container(&dict, &entry);
    }
    dbus_message_iter_close_container(&out, &dict);
    send_reply(m, reply);
}

static void handle_properties_set(Mpris *m, DBusMessage *msg)
{
    const char *iface = NULL, *prop = NULL;
    DBusMessageIter it;
    dbus_message_iter_init(msg, &it);
    if (dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING)
        goto bad;
    dbus_message_iter_get_basic(&it, &iface);
    if (!dbus_message_iter_next(&it) || dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING)
        goto bad;
    dbus_message_iter_get_basic(&it, &prop);
    if (!dbus_message_iter_next(&it) || dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_VARIANT)
        goto bad;
    DBusMessageIter var;
    dbus_message_iter_recurse(&it, &var);

    if (strcmp(iface, MPRIS_PLAYER_IFACE) == 0 && strcmp(prop, "Volume") == 0) {
        if (dbus_message_iter_get_arg_type(&var) != DBUS_TYPE_DOUBLE) {
            send_error(m, msg, DBUS_ERROR_INVALID_ARGS, "Volume must be a double");
            return;
        }
        double v;
        dbus_message_iter_get_basic(&var, &v);
        if (m->ops.set_volume)
            m->ops.set_volume(m->ops.userdata, v);
    } else if (strcmp(iface, MPRIS_PLAYER_IFACE) == 0 &&
               strcmp(prop, "LoopStatus") == 0) {
        if (dbus_message_iter_get_arg_type(&var) != DBUS_TYPE_STRING) {
            send_error(m, msg, DBUS_ERROR_INVALID_ARGS, "LoopStatus must be a string");
            return;
        }
        const char *s = NULL;
        dbus_message_iter_get_basic(&var, &s);
        if (!s || (strcmp(s, "None") != 0 && strcmp(s, "Track") != 0 &&
                   strcmp(s, "Playlist") != 0)) {
            send_error(m, msg, DBUS_ERROR_INVALID_ARGS, "Invalid LoopStatus");
            return;
        }
        if (m->ops.set_loop_status)
            m->ops.set_loop_status(m->ops.userdata, s);
    } else if (strcmp(iface, MPRIS_PLAYER_IFACE) == 0 &&
               (strcmp(prop, "Rate") == 0 || strcmp(prop, "Shuffle") == 0)) {
        /* Accepted for compatibility; defaults are fixed. */
    } else {
        const char *sig = prop_signature(iface, prop);
        if (!sig) {
            send_error(m, msg, "org.freedesktop.DBus.Error.UnknownProperty",
                       "Unknown property");
            return;
        }
        send_error(m, msg, "org.freedesktop.DBus.Error.PropertyReadOnly",
                   "Property is read-only");
        return;
    }
    send_reply(m, dbus_message_new_method_return(msg));
    return;
bad:
    send_error(m, msg, DBUS_ERROR_INVALID_ARGS, "Invalid Set arguments");
}

static void handle_root_method(Mpris *m, DBusMessage *msg, const char *member)
{
    if (strcmp(member, "Quit") == 0) {
        send_reply(m, dbus_message_new_method_return(msg));
        if (m->ops.quit)
            m->ops.quit(m->ops.userdata);
        return;
    }
    if (strcmp(member, "Raise") == 0) {
        send_reply(m, dbus_message_new_method_return(msg));
        return;
    }
    send_error(m, msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
}

static void handle_player_method(Mpris *m, DBusMessage *msg, const char *member)
{
    if (strcmp(member, "Play") == 0) {
        if (m->ops.play)
            m->ops.play(m->ops.userdata);
    } else if (strcmp(member, "Pause") == 0) {
        if (m->ops.pause)
            m->ops.pause(m->ops.userdata);
    } else if (strcmp(member, "PlayPause") == 0) {
        if (m->ops.play_pause)
            m->ops.play_pause(m->ops.userdata);
    } else if (strcmp(member, "Stop") == 0) {
        if (m->ops.stop)
            m->ops.stop(m->ops.userdata);
    } else if (strcmp(member, "Next") == 0) {
        if (m->ops.next)
            m->ops.next(m->ops.userdata);
    } else if (strcmp(member, "Previous") == 0) {
        if (m->ops.previous)
            m->ops.previous(m->ops.userdata);
    } else if (strcmp(member, "Seek") == 0) {
        dbus_int64_t offset = 0;
        if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_INT64, &offset,
                                   DBUS_TYPE_INVALID)) {
            send_error(m, msg, DBUS_ERROR_INVALID_ARGS, "Expected offset in microseconds");
            return;
        }
        if (m->ops.seek)
            m->ops.seek(m->ops.userdata, (int64_t)offset);
    } else if (strcmp(member, "SetPosition") == 0) {
        const char *trackid = NULL;
        dbus_int64_t pos = 0;
        if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_OBJECT_PATH, &trackid,
                                   DBUS_TYPE_INT64, &pos, DBUS_TYPE_INVALID)) {
            send_error(m, msg, DBUS_ERROR_INVALID_ARGS, "Expected object path and position");
            return;
        }
        MprisState st;
        get_state(m, &st);
        char expected[64] = "";
        if (st.has_track)
            track_id_path(st.track_id, expected, sizeof(expected));
        if (st.has_track && strcmp(expected, trackid) == 0 && m->ops.set_position)
            m->ops.set_position(m->ops.userdata, (int64_t)pos);
    } else if (strcmp(member, "OpenUri") == 0) {
        const char *uri = NULL;
        if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &uri,
                                   DBUS_TYPE_INVALID)) {
            send_error(m, msg, DBUS_ERROR_INVALID_ARGS, "Expected URI");
            return;
        }
        if (m->ops.open_uri)
            m->ops.open_uri(m->ops.userdata, uri);
    } else {
        send_error(m, msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
        return;
    }
    send_reply(m, dbus_message_new_method_return(msg));
}

static DBusHandlerResult message_handler(DBusConnection *conn, DBusMessage *msg,
                                         void *user_data)
{
    Mpris *m = user_data;
    (void)conn;
    if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_METHOD_CALL)
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    const char *iface = dbus_message_get_interface(msg);
    const char *member = dbus_message_get_member(msg);
    if (!iface || !member)
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    if (strcmp(iface, "org.freedesktop.DBus.Properties") == 0) {
        if (strcmp(member, "Get") == 0)
            handle_properties_get(m, msg);
        else if (strcmp(member, "GetAll") == 0)
            handle_properties_get_all(m, msg);
        else if (strcmp(member, "Set") == 0)
            handle_properties_set(m, msg);
        else
            send_error(m, msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (strcmp(iface, "org.freedesktop.DBus.Introspectable") == 0 &&
        strcmp(member, "Introspect") == 0) {
        DBusMessage *reply = dbus_message_new_method_return(msg);
        DBusMessageIter it;
        dbus_message_iter_init_append(reply, &it);
        const char *xml = introspection_xml;
        dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &xml);
        send_reply(m, reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (strcmp(iface, "org.freedesktop.DBus.Peer") == 0 &&
        strcmp(member, "Ping") == 0) {
        send_reply(m, dbus_message_new_method_return(msg));
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (strcmp(iface, MPRIS_ROOT_IFACE) == 0) {
        handle_root_method(m, msg, member);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (strcmp(iface, MPRIS_PLAYER_IFACE) == 0) {
        handle_player_method(m, msg, member);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    send_error(m, msg, DBUS_ERROR_UNKNOWN_INTERFACE, "Unknown interface");
    return DBUS_HANDLER_RESULT_HANDLED;
}

static const DBusObjectPathVTable object_vtable = {
    .message_function = message_handler,
};

Mpris *mpris_new(const MprisOps *ops)
{
    Mpris *m = calloc(1, sizeof(*m));
    if (!m)
        abort();
    if (ops)
        m->ops = *ops;
    m->fd = -1;

    DBusError err;
    dbus_error_init(&err);
    m->conn = dbus_bus_get(DBUS_BUS_SESSION, &err);
    if (!m->conn) {
        fprintf(stderr, "ulisten: MPRIS unavailable (%s)\n",
                err.message ? err.message : "no session bus");
        dbus_error_free(&err);
        return m;
    }
    dbus_connection_set_exit_on_disconnect(m->conn, FALSE);

    int rc = dbus_bus_request_name(m->conn, MPRIS_BUS_NAME,
                                   DBUS_NAME_FLAG_DO_NOT_QUEUE, &err);
    if (dbus_error_is_set(&err) ||
        (rc != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER &&
         rc != DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER)) {
        fprintf(stderr, "ulisten: MPRIS bus name unavailable (%s)\n",
                err.message ? err.message : "already owned");
        dbus_error_free(&err);
        dbus_connection_unref(m->conn);
        m->conn = NULL;
        return m;
    }
    if (!dbus_connection_register_object_path(m->conn, MPRIS_PATH, &object_vtable, m)) {
        fprintf(stderr, "ulisten: failed to register MPRIS object path\n");
        dbus_bus_release_name(m->conn, MPRIS_BUS_NAME, NULL);
        dbus_connection_unref(m->conn);
        m->conn = NULL;
        return m;
    }
    dbus_connection_get_unix_fd(m->conn, &m->fd);
    dbus_connection_flush(m->conn);
    return m;
}

void mpris_free(Mpris *m)
{
    if (!m)
        return;
    if (m->conn) {
        dbus_connection_unregister_object_path(m->conn, MPRIS_PATH);
        dbus_bus_release_name(m->conn, MPRIS_BUS_NAME, NULL);
        dbus_connection_flush(m->conn);
        dbus_connection_unref(m->conn);
    }
    cache_clear(m);
    free(m);
}

int mpris_fd(const Mpris *m)
{
    return m && m->conn ? m->fd : -1;
}

void mpris_dispatch(Mpris *m)
{
    if (!m || !m->conn)
        return;
    dbus_connection_read_write_dispatch(m->conn, 0);
    dbus_connection_flush(m->conn);
}

void mpris_emit_seeked(Mpris *m, int64_t position_us)
{
    if (!m || !m->conn)
        return;
    DBusMessage *sig = dbus_message_new_signal(MPRIS_PATH, MPRIS_PLAYER_IFACE, "Seeked");
    if (!sig)
        return;
    dbus_int64_t pos = (dbus_int64_t)position_us;
    dbus_message_append_args(sig, DBUS_TYPE_INT64, &pos, DBUS_TYPE_INVALID);
    dbus_connection_send(m->conn, sig, NULL);
    dbus_message_unref(sig);
    dbus_connection_flush(m->conn);
}

void mpris_update(Mpris *m)
{
    if (!m)
        return;
    MprisState st;
    get_state(m, &st);

    if (!m->conn) {
        /* Keep cache unused without emitting. */
        return;
    }

    MprisCache *c = &m->cache;
    int first = !c->valid;
    int ch_status = first || str_diff(st.playback_status, c->status);
    int ch_loop = first || str_diff(st.loop_status, c->loop_status);
    int ch_meta = first || st.has_track != c->has_track || st.track_id != c->track_id ||
                  str_diff(st.title, c->title) || str_diff(st.artist, c->artist) ||
                  str_diff(st.url, c->url) || str_diff(st.art_url, c->art_url) ||
                  st.duration_us != c->duration_us;
    int ch_vol = first || st.volume != c->volume;
    int ch_caps = first || st.can_play != c->can_play || st.can_pause != c->can_pause ||
                  st.can_go_next != c->can_go_next ||
                  st.can_go_previous != c->can_go_previous || st.can_seek != c->can_seek;

    if (!ch_status && !ch_loop && !ch_meta && !ch_vol && !ch_caps)
        return;

    DBusMessage *sig = dbus_message_new_signal(MPRIS_PATH,
                                               "org.freedesktop.DBus.Properties",
                                               "PropertiesChanged");
    if (!sig)
        return;
    DBusMessageIter it, dict, inv;
    dbus_message_iter_init_append(sig, &it);
    const char *iface = MPRIS_PLAYER_IFACE;
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
    if (ch_status)
        put_str(&dict, "PlaybackStatus", st.playback_status);
    if (ch_loop)
        put_str(&dict, "LoopStatus", st.loop_status);
    if (ch_meta) {
        DBusMessageIter entry, var;
        const char *key = "Metadata";
        dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "a{sv}", &var);
        append_metadata(&var, &st);
        dbus_message_iter_close_container(&entry, &var);
        dbus_message_iter_close_container(&dict, &entry);
    }
    if (ch_vol)
        put_double(&dict, "Volume", st.volume);
    if (ch_caps) {
        put_bool(&dict, "CanGoNext", st.can_go_next);
        put_bool(&dict, "CanGoPrevious", st.can_go_previous);
        put_bool(&dict, "CanPlay", st.can_play);
        put_bool(&dict, "CanPause", st.can_pause);
        put_bool(&dict, "CanSeek", st.can_seek);
        put_bool(&dict, "CanControl", true);
    }
    dbus_message_iter_close_container(&it, &dict);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &inv);
    dbus_message_iter_close_container(&it, &inv);
    dbus_connection_send(m->conn, sig, NULL);
    dbus_message_unref(sig);
    dbus_connection_flush(m->conn);

    if (ch_status) {
        free(c->status);
        c->status = xstrdup0(st.playback_status);
    }
    if (ch_loop) {
        free(c->loop_status);
        c->loop_status = xstrdup0(st.loop_status);
    }
    if (ch_meta) {
        free(c->title);
        c->title = st.title ? xstrdup0(st.title) : NULL;
        free(c->artist);
        c->artist = st.artist ? xstrdup0(st.artist) : NULL;
        free(c->url);
        c->url = st.url ? xstrdup0(st.url) : NULL;
        free(c->art_url);
        c->art_url = st.art_url ? xstrdup0(st.art_url) : NULL;
        c->has_track = st.has_track;
        c->track_id = st.track_id;
        c->duration_us = st.duration_us;
    }
    if (ch_vol)
        c->volume = st.volume;
    if (ch_caps) {
        c->can_play = st.can_play;
        c->can_pause = st.can_pause;
        c->can_go_next = st.can_go_next;
        c->can_go_previous = st.can_go_previous;
        c->can_seek = st.can_seek;
    }
    c->valid = 1;
}
