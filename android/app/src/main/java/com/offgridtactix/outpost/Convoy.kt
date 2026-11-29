package com.offgridtactix.outpost

import android.content.Context
import android.util.Base64
import org.json.JSONArray
import org.json.JSONObject
import java.security.SecureRandom

/**
 * A convoy = one Meshtastic secondary channel (index 1-7) with its own PSK.
 * All OVL1 traffic (waypoints, POI, check-ins, breadcrumbs, convoy chat) rides
 * the active convoy's channel. Strangers' nodes relay the packets but cannot
 * decrypt them. Encryption hides *content*, not *presence*: your radio still
 * appears in other users' node lists.
 */
data class Convoy(
    val id: String,
    val name: String,
    val channelIndex: Int,   // 1..7
    val pskBase64: String,   // raw PSK bytes, base64 ("" for use-only radio rooms)
    val isPublic: Boolean,
    var sosPublic: Boolean = true,
    var lowProfile: Boolean = false,
    /** Room category: one of Convoys.CATEGORIES (12 since 0.9.32).
     *  Records without one default GENERAL. */
    var category: String = "GENERAL",
    /** True when the room was recognized from the radio's own channel table.
     *  The PSK never leaves the radio, so use-only rooms can't re-share invites. */
    var useOnly: Boolean = false,
    /** Room admins (0.9.15): node numbers of the room's admins; the
     *  creator is the first admin. An EMPTY list means an OPEN room —
     *  bulletins and polls work for everyone, exactly as before this
     *  feature (all pre-0.9.15 records load open). In an admin'd room
     *  only admins can post bulletins and create polls; enforcement is
     *  client-side etiquette on a shared-key mesh (every Outpost
     *  client ignores non-admin bulletins and polls), not crypto. */
    var admins: List<Long> = emptyList(),
    /** True when this phone created the room (0.9.15). Pre-0.9.15
     *  records carry no such mark and load false — the Claim Admin
     *  flow in room settings therefore covers open rooms generally. */
    var createdHere: Boolean = false
) {
    fun pskBytes(): ByteArray = Base64.decode(pskBase64, Base64.DEFAULT)
}

/** Latest camp bulletin pinned in a room (one per channel). */
data class Bulletin(val text: String, val from: String, val time: Long)

object Bulletins {
    private const val PREFS = "overland_bulletins"

    private fun prefs(ctx: Context) =
        ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    fun get(ctx: Context, channel: Int): Bulletin? {
        return try {
            val raw = prefs(ctx).getString("ch$channel", null) ?: return null
            val j = JSONObject(raw)
            Bulletin(j.getString("text"), j.optString("from", ""), j.optLong("time", 0))
        } catch (_: Exception) { null }
    }

    fun set(ctx: Context, channel: Int, b: Bulletin) {
        try {
            val j = JSONObject()
            j.put("text", b.text); j.put("from", b.from); j.put("time", b.time)
            prefs(ctx).edit().putString("ch$channel", j.toString()).apply()
        } catch (_: Exception) {}
    }
}

object Convoys {
    /** Invite code: prefix + base64url(JSON{name, idx, psk, pub, cat}).
     *  0.8.0 generates OUTPOST: codes; pre-0.8.0 OVLCONVOY1: codes still parse. */
    const val INVITE_PREFIX = "OUTPOST:"
    const val LEGACY_INVITE_PREFIX = "OVLCONVOY1:"
    /** All-rooms bundle invite (0.9.10, console 0.9.41 parity):
     *  prefix + base64url(JSON {"v":2,"rooms":[[name, idx, pskB64,
     *  pub01, category], …]}) — every room except channel 0.
     *  0.9.15: each tuple may carry a 6th element, the admin csv. */
    const val BUNDLE_PREFIX = "OUTPOST-ALL:"
    private const val PREFS = "overland_convoys"
    private const val KEY_LIST = "convoys"
    private const val KEY_ACTIVE = "active_id"

    /** Room categories (invite `cat` field) — the console's full
     *  list in the CANONICAL ORDER (console 0.9.74; owner order
     *  2026-10-24): GENERAL first (the neutral default), then
     *  physical locations, activities, groupings. Wire values are
     *  the full uppercase names; HUNTING/FISHING is a display
     *  label — the wire stays HUNTING. An unknown or absent `cat`
     *  falls back to GENERAL everywhere (0.9.32; the fallback was
     *  CONVOY through 0.9.31). Every picker and listing follows
     *  this order. */
    val CATEGORIES = listOf("GENERAL", "LOCAL", "TRAIL", "OUTPOST", "BASECAMP",
        "EVENT", "HUNTING", "EXPEDITION", "RESCUE", "FLEET", "CONVOY", "FLOTILLA")

    /** Why a user would pick each category — the owner's text,
     *  verbatim from the console (ROOM_CAT_DESC, console 0.9.74).
     *  Index-parallel with CATEGORIES. Shown in the Room Category
     *  Definitions popup (0.9.35: the pick lists show bare labels
     *  only — the descriptions ellipsized mid-word in the dropdown;
     *  the definitions link under each picker carries them). */
    val CATEGORY_DESCS = listOf(
        "Any group, any purpose. The neutral default, with none of the extras.",
        "Neighbors and nearby groups who talk often. Leads with bulletins and everyday chat.",
        "Out on the trail together. Leads with waypoints and navigation.",
        "A work crew or a base of operations. Leads with bulletins and coordination.",
        "A camp that stays put while groups come and go. Leads with bulletins.",
        "A one-off gathering — a race, a rally, a weekend. Leads with bulletins and check-ins.",
        "Hunting and fishing parties. Leads with positions and waypoints.",
        "Long, multi-day trips into remote country. Leads with waypoints, check-ins, and trip tools.",
        "Search and rescue work. Leads with positions, check-ins, and overdue alerts.",
        "On-road fleets and touring groups. Leads with the map, check-ins, and dispatch bulletins.",
        "Vehicles traveling together off-road. Leads with driving tools, positions, and check-ins.",
        "Boats traveling together. Leads with positions and navigation.")

    /** Short display label for a category code (badges, headers);
     *  unknown codes fall back to General, like the wire rule. */
    fun categoryLabel(code: String): String = when (code) {
        "GENERAL" -> "General"
        "LOCAL" -> "Local"
        "TRAIL" -> "Trail"
        "OUTPOST" -> "Outpost"
        "BASECAMP" -> "Basecamp"
        "EVENT" -> "Event"
        "HUNTING" -> "Hunting/Fishing"
        "EXPEDITION" -> "Expedition"
        "RESCUE" -> "Rescue"
        "FLEET" -> "Fleet"
        "CONVOY" -> "Convoy"
        "FLOTILLA" -> "Flotilla"
        else -> "General"
    }

    /** Picker options: the BARE category labels only (0.9.35,
     *  owner — the "LABEL — description" strings the pick lists
     *  carried through 0.9.34 ellipsized mid-word in the dropdown;
     *  the descriptions live in the Room Category Definitions
     *  popup, one link under each picker). The wire value is the
     *  bare code (first element). Index-parallel with CATEGORIES —
     *  the pickers index both lists with one position. */
    val CATEGORY_OPTIONS: List<Pair<String, String>> =
        CATEGORIES.map { code -> code to categoryLabel(code).uppercase() }

    /** Categories whose rooms lead with the bulletin composer
     *  (console emphasis rule): BASECAMP, OUTPOST, LOCAL, EVENT.
     *  FLEET joined the set in 0.9.21 — dispatch updates are a fleet
     *  room's core — while its Room Tools order stays CONVOY's. */
    val BULLETIN_LEAD = setOf("BASECAMP", "OUTPOST", "LOCAL", "EVENT", "FLEET")

    /** Max seconds for low-profile mode (position report ~1x/day). */
    const val LOW_PROFILE_SECS = 86400L
    /** Standard Meshtastic position interval used when low-profile is off. */
    const val NORMAL_SECS = 900L

    /** Private convoy: random 256-bit key. Public convoy: 1-byte 0x01
     *  = Meshtastic "default key" shorthand (firmware Channels.cpp). */
    fun generatePsk(isPublic: Boolean): ByteArray =
        if (isPublic) byteArrayOf(0x01)
        else ByteArray(32).also { SecureRandom().nextBytes(it) }

    /** Node number as the 8-hex string used in admin lists, on the
     *  wire (RADM csv, invite `adm`) and in stored records. */
    fun adminHex(id: Long): String = "%08x".format(id.toInt())

    /** Parse one 8-hex admin id; null when malformed. */
    fun parseAdminHex(s: String): Long? {
        val t = s.trim().lowercase()
        if (t.length != 8 || !t.all { it in '0'..'9' || it in 'a'..'f' }) return null
        return t.toLongOrNull(16)
    }

    fun inviteCode(c: Convoy): String {
        val j = JSONObject()
        j.put("name", c.name)
        j.put("idx", c.channelIndex)
        j.put("psk", c.pskBase64)
        j.put("pub", c.isPublic)
        j.put("cat", c.category)
        // 0.9.15: the admin list rides new invite codes (`adm`, first
        // entry = the creator). Older clients ignore the unknown key;
        // codes WITHOUT `adm` join as open rooms, as before.
        if (c.admins.isNotEmpty()) {
            val adm = JSONArray()
            c.admins.forEach { adm.put(adminHex(it)) }
            j.put("adm", adm)
        }
        val raw = j.toString().toByteArray(Charsets.UTF_8)
        return INVITE_PREFIX + Base64.encodeToString(raw, Base64.URL_SAFE or Base64.NO_WRAP)
    }

    /** Parse an invite code pasted by the user. Both OUTPOST: (0.8.0+) and
     *  legacy OVLCONVOY1: codes are accepted; legacy codes carry no `cat`
     *  and default to GENERAL. Null = invalid. */
    fun parseInvite(code: String): Convoy? {
        val t = code.trim()
        val payload = when {
            t.startsWith(INVITE_PREFIX) -> t.removePrefix(INVITE_PREFIX)
            t.startsWith(LEGACY_INVITE_PREFIX) -> t.removePrefix(LEGACY_INVITE_PREFIX)
            else -> return null
        }
        return try {
            val raw = Base64.decode(payload, Base64.URL_SAFE or Base64.NO_WRAP)
            val j = JSONObject(String(raw, Charsets.UTF_8))
            val idx = j.optInt("idx", -1)
            val psk = j.optString("psk", "")
            if (idx !in 1..7 || psk.isEmpty()) return null
            // validate psk decodes and is a legal Meshtastic size (1-byte shorthand, 16, or 32)
            val pskBytes = Base64.decode(psk, Base64.DEFAULT)
            if (pskBytes.size != 1 && pskBytes.size != 16 && pskBytes.size != 32) return null
            val cat = j.optString("cat", "GENERAL").uppercase()
            // 0.9.15: `adm` (0.9.15+ codes only) seeds the admin list;
            // absent or malformed entries leave the room open.
            val admArr = j.optJSONArray("adm")
            val admins = mutableListOf<Long>()
            if (admArr != null) for (i in 0 until admArr.length()) {
                parseAdminHex(admArr.optString(i, ""))?.let {
                    if (it !in admins) admins.add(it)
                }
            }
            Convoy(
                id = "c${System.currentTimeMillis()}",
                name = j.optString("name", "Room").take(24).ifBlank { "Room" },
                channelIndex = idx,
                pskBase64 = psk,
                isPublic = j.optBoolean("pub", false),
                category = if (cat in CATEGORIES) cat else "GENERAL",
                admins = admins
            )
        } catch (_: Exception) { null }
    }

    /** Generate an all-rooms bundle code for [rooms] (records with a
     *  key only — use-only rooms can't be re-shared). Null when there
     *  is nothing to bundle. Format identical to the console's. */
    fun bundleInvite(rooms: List<Convoy>): String? {
        val rs = rooms.filter { it.channelIndex in 1..7 && it.pskBase64.isNotEmpty() }
            .sortedBy { it.channelIndex }
        if (rs.isEmpty()) return null
        val arr = JSONArray()
        rs.forEach { c ->
            val t = JSONArray()
            t.put(c.name.take(24)); t.put(c.channelIndex); t.put(c.pskBase64)
            t.put(if (c.isPublic) 1 else 0)
            t.put(if (c.category in CATEGORIES) c.category else "GENERAL")
            // 0.9.15: optional 6th element — the admin list as a csv of
            // 8-hex ids ("" for an open room). Older parsers read only
            // elements 0-4 and ignore it.
            t.put(c.admins.joinToString(",") { adminHex(it) })
            arr.put(t)
        }
        val j = JSONObject(); j.put("v", 2); j.put("rooms", arr)
        val raw = j.toString().toByteArray(Charsets.UTF_8)
        return BUNDLE_PREFIX + Base64.encodeToString(raw,
            Base64.URL_SAFE or Base64.NO_WRAP)
    }

    /** Parse an all-rooms bundle code into room templates (the caller
     *  assigns slots — a bundle room's own slot is a preference, not a
     *  claim). Console-identical validation: idx 1..7, key 1/16/32.
     *  Null = invalid. */
    fun parseBundleInvite(code: String): List<Convoy>? {
        val t = code.trim()
        if (!t.startsWith(BUNDLE_PREFIX)) return null
        return try {
            val raw = Base64.decode(t.removePrefix(BUNDLE_PREFIX),
                Base64.URL_SAFE or Base64.NO_WRAP)
            val j = JSONObject(String(raw, Charsets.UTF_8))
            val arr = j.optJSONArray("rooms") ?: return null
            if (arr.length() == 0) return null
            val out = mutableListOf<Convoy>()
            for (i in 0 until arr.length()) {
                val tup = arr.optJSONArray(i) ?: return null
                val idx = tup.optInt(1, -1)
                if (idx !in 1..7) return null
                val psk = tup.optString(2, "")
                val pskBytes = try { Base64.decode(psk, Base64.DEFAULT) }
                    catch (_: Exception) { return null }
                if (pskBytes.size != 1 && pskBytes.size != 16 &&
                    pskBytes.size != 32) return null
                val cat = tup.optString(4, "GENERAL").uppercase()
                // 0.9.15: optional 6th element — admin csv (see above).
                val admCsv = tup.optString(5, "")
                val admins = admCsv.split(",")
                    .mapNotNull { parseAdminHex(it) }.distinct()
                out.add(Convoy(
                    id = "c${System.currentTimeMillis()}$i",
                    name = tup.optString(0, "Room").take(24).ifBlank { "Room" },
                    channelIndex = idx, pskBase64 = psk,
                    isPublic = tup.optInt(3, 0) != 0,
                    category = if (cat in CATEGORIES) cat else "GENERAL",
                    admins = admins))
            }
            out
        } catch (_: Exception) { null }
    }

    // ---------- forgotten-room tombstones (adoption parity) ----------
    // A room the user explicitly left stays left: adoption from the
    // radio skips any (slot, key) pair recorded here. A re-keyed
    // channel (different key) is a different room and adopts fresh.

    private const val KEY_FORGOTTEN = "forgotten"

    fun forgotten(ctx: Context): MutableSet<String> =
        (prefs(ctx).getStringSet(KEY_FORGOTTEN, emptySet()) ?: emptySet())
            .toMutableSet()

    fun forget(ctx: Context, channelIndex: Int, pskBase64: String) {
        if (pskBase64.isEmpty()) return
        val f = forgotten(ctx)
        if (f.add("$channelIndex:$pskBase64"))
            prefs(ctx).edit().putStringSet(KEY_FORGOTTEN, f).apply()
    }

    /** Un-tombstone a slot (0.9.17): an explicit create / join on a
     *  channel clears every tombstone recorded for that slot, so a
     *  deliberate re-join always wins over an old Leave — whatever
     *  key the forgotten room carried. */
    fun unforget(ctx: Context, channelIndex: Int) {
        val f = forgotten(ctx)
        val kept = f.filter { !it.startsWith("$channelIndex:") }.toSet()
        if (kept.size != f.size)
            prefs(ctx).edit().putStringSet(KEY_FORGOTTEN, kept).apply()
    }

    // ---------- persistence (SharedPreferences, org.json — zero deps) ----------

    private fun prefs(ctx: Context) =
        ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    fun list(ctx: Context): MutableList<Convoy> {
        val out = mutableListOf<Convoy>()
        try {
            val arr = JSONArray(prefs(ctx).getString(KEY_LIST, "[]"))
            for (i in 0 until arr.length()) {
                val j = arr.getJSONObject(i)
                out.add(Convoy(
                    id = j.getString("id"),
                    name = j.getString("name"),
                    channelIndex = j.getInt("idx"),
                    pskBase64 = j.getString("psk"),
                    isPublic = j.getBoolean("pub"),
                    sosPublic = j.optBoolean("sosPub", true),
                    lowProfile = j.optBoolean("lowProf", false),
                    // migration: pre-0.8.0 records have no cat/useOnly → GENERAL, full
                    category = j.optString("cat", "GENERAL").uppercase()
                        .takeIf { it in CATEGORIES } ?: "GENERAL",
                    useOnly = j.optBoolean("useOnly", false),
                    // migration: pre-0.9.15 records have no adm/own →
                    // open room, not created here.
                    admins = parseAdmins(j.optJSONArray("adm")),
                    createdHere = j.optBoolean("own", false)
                ))
            }
        } catch (_: Exception) {}
        return out
    }

    fun save(ctx: Context, list: List<Convoy>) {
        val arr = JSONArray()
        list.forEach { c ->
            val j = JSONObject()
            j.put("id", c.id); j.put("name", c.name); j.put("idx", c.channelIndex)
            j.put("psk", c.pskBase64); j.put("pub", c.isPublic)
            j.put("sosPub", c.sosPublic); j.put("lowProf", c.lowProfile)
            j.put("cat", c.category); j.put("useOnly", c.useOnly)
            // 0.9.15: admin list (8-hex strings) + created-here mark.
            val adm = JSONArray()
            c.admins.forEach { adm.put(adminHex(it)) }
            j.put("adm", adm); j.put("own", c.createdHere)
            arr.put(j)
        }
        prefs(ctx).edit().putString(KEY_LIST, arr.toString()).apply()
    }

    /** Stored `adm` array → admin node numbers (malformed entries
     *  skipped; absent array = open room). */
    private fun parseAdmins(arr: JSONArray?): List<Long> {
        if (arr == null) return emptyList()
        val out = mutableListOf<Long>()
        for (i in 0 until arr.length()) {
            parseAdminHex(arr.optString(i, ""))?.let { if (it !in out) out.add(it) }
        }
        return out
    }

    fun active(ctx: Context): Convoy? {
        val id = prefs(ctx).getString(KEY_ACTIVE, null) ?: return null
        return list(ctx).find { it.id == id }
    }

    /** The persisted active-room id without resolving it — the 0.9.4 room
     *  union resolves it against stored rooms AND adopted radio rooms
     *  (synthetic ids "radio<idx>"), which the store alone cannot see. */
    fun activeId(ctx: Context): String? = prefs(ctx).getString(KEY_ACTIVE, null)

    fun setActive(ctx: Context, id: String?) {
        prefs(ctx).edit().putString(KEY_ACTIVE, id).apply()
    }

    fun firstFreeChannel(existing: List<Convoy>): Int? =
        (1..7).firstOrNull { i -> existing.none { it.channelIndex == i } }
}
