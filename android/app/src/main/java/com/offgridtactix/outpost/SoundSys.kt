package com.offgridtactix.outpost

import android.app.NotificationChannel
import android.app.NotificationManager
import android.content.Context
import android.media.AudioAttributes
import android.media.RingtoneManager
import android.net.Uri

/** Notification sound routing (0.9.74 overhaul).
 *
 *  Six categories in the owner's taxonomy — Direct Messages, Room
 *  Messages, System Messages, New Node Found, Geo-fence Alert,
 *  Flock Alert — each with its OWN bundled default tone (res/raw),
 *  so a notification is identifiable by ear. A category's sound can
 *  be changed (Outpost Pro) to another bundled tone, the phone's
 *  default, silent, or a custom sound picked from the phone; a room
 *  can carry its own override on top of Room Messages.
 *
 *  Android locks a channel's sound at creation, so routing is
 *  channel-per-(category, sound): every distinct choice lives on
 *  its own channel id (base + variant suffix), created on demand.
 *  When a choice changes, the stale variant channel is deleted, so
 *  the system's notification list never accumulates dead rows. The
 *  pre-0.9.74 channels ("messages", "messages2", "nodes", the old
 *  "geofence_alerts" / "alpr_alerts") are deleted by
 *  MainActivity.createNotificationChannels — that also retires the
 *  duplicate "Messages" rows the old chime fix left behind.
 *
 *  Choices live in the uiPrefs file ("overland_ui", the UI_PREFS
 *  file) as "snd_<key>": "default" | "tone:<res>" | "system" |
 *  "silent" | "custom:<uri>". Per-room overrides use the key
 *  "snd_room_<channelIndex>". Everything here is Context-first and
 *  holds no Activity state, so background posters (the ALPR alert
 *  engine) can resolve their channel through the same code. */
object SoundSys {

    data class SoundCat(val id: String, val label: String,
                        val base: String, val importance: Int,
                        val defTone: String, val vibrate: Boolean)

    val CATS = listOf(
        SoundCat("dm", "Direct Messages", "direct_messages",
            NotificationManager.IMPORTANCE_HIGH, "tone_dm", true),
        SoundCat("room", "Room Messages", "room_messages",
            NotificationManager.IMPORTANCE_HIGH, "tone_room", true),
        SoundCat("system", "System Messages", "system_messages",
            NotificationManager.IMPORTANCE_DEFAULT, "tone_system", false),
        SoundCat("node", "New Node Found", "node_alerts",
            NotificationManager.IMPORTANCE_DEFAULT, "tone_node", false),
        SoundCat("geofence", "Geo-fence Alert", "geofence_alerts_v2",
            NotificationManager.IMPORTANCE_HIGH, "tone_geofence", true),
        SoundCat("flock", "Flock Alert", "alpr_alerts_v2",
            NotificationManager.IMPORTANCE_HIGH, "tone_flock", true))

    /** The bundled tones (res/raw), with picker names. */
    val TONES = listOf(
        "tone_dm" to "Two-Note Rise",
        "tone_room" to "Warm Bell",
        "tone_system" to "Soft Double",
        "tone_node" to "Bright Pair",
        "tone_geofence" to "Rising Steps",
        "tone_flock" to "Triple Pulse")

    fun cat(id: String): SoundCat = CATS.first { it.id == id }

    fun toneName(res: String): String =
        TONES.firstOrNull { it.first == res }?.second ?: res

    fun toneUri(ctx: Context, res: String): Uri {
        val id = ctx.resources.getIdentifier(res, "raw", ctx.packageName)
        return Uri.parse("android.resource://${ctx.packageName}/$id")
    }

    private fun prefs(ctx: Context) =
        ctx.getSharedPreferences("overland_ui", Context.MODE_PRIVATE)

    /** The stored choice for a prefs key ("dm", "room_3", ...). */
    fun choice(ctx: Context, key: String): String =
        prefs(ctx).getString("snd_$key", "default") ?: "default"

    /** Ensure + return the channel id realizing [choice] for a
     *  category base. [idSuffix] separates per-room variants. */
    private fun ensureChannel(ctx: Context, base: String, name: String,
                              importance: Int, vibrate: Boolean,
                              defTone: String, choice: String,
                              idSuffix: String = ""): String {
        val variant = when {
            choice == "default" -> ""
            choice.startsWith("tone:") -> "__t_" +
                choice.removePrefix("tone:")
            choice == "system" -> "__sys"
            choice == "silent" -> "__silent"
            choice.startsWith("custom:") -> "__c_" + Integer.toHexString(
                choice.removePrefix("custom:").hashCode())
            else -> ""
        }
        val id = base + idSuffix + variant
        val nm = ctx.getSystemService(Context.NOTIFICATION_SERVICE)
            as NotificationManager
        if (nm.getNotificationChannel(id) == null) {
            val ch = NotificationChannel(id, name + when {
                choice == "silent" -> " (silent)"
                choice.startsWith("custom:") -> " (custom)"
                else -> ""
            }, importance)
            val attrs = AudioAttributes.Builder()
                .setUsage(AudioAttributes.USAGE_NOTIFICATION)
                .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
                .build()
            when {
                choice == "silent" -> {
                    ch.setSound(null, null)
                    ch.enableVibration(false)
                    ch.setVibrationPattern(null)
                }
                choice == "system" -> ch.setSound(
                    RingtoneManager.getDefaultUri(
                        RingtoneManager.TYPE_NOTIFICATION), attrs)
                choice.startsWith("custom:") -> ch.setSound(
                    Uri.parse(choice.removePrefix("custom:")), attrs)
                choice.startsWith("tone:") -> ch.setSound(
                    toneUri(ctx, choice.removePrefix("tone:")), attrs)
                else -> ch.setSound(toneUri(ctx, defTone), attrs)
            }
            if (choice != "silent") ch.enableVibration(vibrate)
            nm.createNotificationChannel(ch)
        }
        return id
    }

    /** Record the channel a target currently posts to; when it
     *  changes, delete the stale variant (never the category base —
     *  the base is another choice's home). */
    private fun track(ctx: Context, prefKey: String, newId: String,
                      base: String?) {
        val p = prefs(ctx)
        val old = p.getString(prefKey, null)
        if (old != null && old != newId && old != base) {
            (ctx.getSystemService(Context.NOTIFICATION_SERVICE)
                as NotificationManager).deleteNotificationChannel(old)
        }
        if (old != newId) p.edit().putString(prefKey, newId).apply()
    }

    /** The channel a category posts to right now. */
    fun channelFor(ctx: Context, catId: String): String {
        val c = cat(catId)
        val id = ensureChannel(ctx, c.base, c.label, c.importance,
            c.vibrate, c.defTone, choice(ctx, catId))
        track(ctx, "snd_chan_$catId", id, c.base)
        return id
    }

    /** The channel a room message posts to: the room's own override
     *  when it has one, else the Room Messages category channel. */
    fun roomChannel(ctx: Context, roomIdx: Int): String {
        val override = prefs(ctx).getString("snd_room_$roomIdx", null)
            ?: return channelFor(ctx, "room")
        val c = cat("room")
        val id = ensureChannel(ctx, c.base, "Room Messages",
            c.importance, c.vibrate, c.defTone, override, "__r$roomIdx")
        track(ctx, "snd_chan_room_$roomIdx", id, null)
        return id
    }

    /** Store a new choice (null clears a room override) and realize
     *  its channel immediately — which also prunes the stale one. */
    fun setChoice(ctx: Context, key: String, choice: String?) {
        val p = prefs(ctx)
        if (choice == null) p.edit().remove("snd_$key").apply()
        else p.edit().putString("snd_$key", choice).apply()
        when {
            key.startsWith("room_") ->
                key.removePrefix("room_").toIntOrNull()
                    ?.let { roomChannel(ctx, it) }
            CATS.any { it.id == key } -> channelFor(ctx, key)
        }
    }

    /** A human label for the current choice on [key] ("room_3" reads
     *  its override; a room with none reads "Room Messages sound"). */
    fun choiceLabel(ctx: Context, key: String, catId: String): String {
        val ch = if (key == catId) choice(ctx, key)
            else prefs(ctx).getString("snd_$key", null)
                ?: return "Room Messages sound"
        return when {
            ch == "default" -> "Default — ${toneName(cat(catId).defTone)}"
            ch.startsWith("tone:") -> toneName(ch.removePrefix("tone:"))
            ch == "system" -> "Phone's default sound"
            ch == "silent" -> "Silent"
            ch.startsWith("custom:") -> try {
                RingtoneManager.getRingtone(ctx,
                    Uri.parse(ch.removePrefix("custom:")))?.getTitle(ctx)
                    ?: "Custom sound"
            } catch (e: Exception) { "Custom sound" }
            else -> ch
        }
    }
}
