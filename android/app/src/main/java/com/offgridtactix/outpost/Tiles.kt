package com.offgridtactix.outpost

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.Executors
import kotlin.math.*

/**
 * Slippy-map tile layers (0.9.4): Esri street map + Esri satellite.
 * (Streets were CARTO dark until 0.9.72 — CARTO began requiring an
 * API key and serving "API KEY REQUIRED" watermark placeholder
 * tiles, so streets moved to Esri World_Street_Map, the same host
 * family as the satellite layer.)
 *
 * tile.openstreetmap.org is deliberately NOT used — its usage policy
 * blocks embedded apps (the console hit 403s on it). OpenTopoMap was
 * dropped with it; the layer toggle is Plot / Streets / Satellite.
 *
 * Tiles are cached on disk (app cache dir) so tiles fetched while online
 * persist for off-grid use, capped at ~50 MB with oldest-first eviction.
 * Only currently-visible tiles are ever fetched — no prefetching, no bulk
 * scraping. The User-Agent identifies the app per provider policy.
 */
class Tiles(ctx: Context) {
    private val appCtx = ctx.applicationContext ?: ctx
    private val mem = object : LinkedHashMap<String, Bitmap>(32, 0.75f, true) {
        override fun removeEldestEntry(e: MutableMap.MutableEntry<String, Bitmap>): Boolean {
            if (size > 48) { try { e.value.recycle() } catch (_: Exception) {} ; return true }
            return false
        }
    }
    private val exec = Executors.newSingleThreadExecutor()
    private val pending = mutableSetOf<String>()

    /** Called (off the UI thread) when a fetched tile lands — caller should postInvalidate(). */
    var onTile: (() -> Unit)? = null

    data class Tile(val z: Int, val x: Int, val y: Int)

    companion object {
        /** Tile layer ids (also the cache subdirectories). */
        const val LAYER_STREETS = "esri-street"
        const val LAYER_SAT = "esri"
        /** Weather radar OVERLAY (0.9.14): NOAA NEXRAD base-reflectivity
         *  composite tiles, served by Iowa State's IEM tile cache.
         *  Online only — radar is live weather, so cached tiles go
         *  stale after [RADAR_TTL_MS] and are refetched. */
        const val LAYER_RADAR = "radar"
        /** A user-defined XYZ tile source (0.9.14), URL template in
         *  [customTemplate] with {z} / {x} / {y} placeholders. */
        const val LAYER_CUSTOM = "custom"

        /** Radar tiles older than this are treated as missing. */
        const val RADAR_TTL_MS = 10 * 60_000L

        /** The custom source's URL template, set by the UI layer from
         *  its prefs whenever the map is built. */
        @Volatile var customTemplate: String = ""

        /** Attribution line shown on the map for a layer. */
        fun attribution(layer: String): String = when (layer) {
            LAYER_SAT -> "Imagery © Esri, Maxar, Earthstar Geographics"
            LAYER_RADAR -> "Radar © NOAA NEXRAD via Iowa State IEM"
            LAYER_CUSTOM -> "Custom tile source"
            else -> "Streets © Esri, OpenStreetMap contributors"
        }

        /** Web-mercator zoom whose meters/px best matches [metersPerPx] at [lat]. */
        fun zoomFor(metersPerPx: Double, lat: Double): Int {
            val z = ln(156543.03392 * cos(Math.toRadians(lat)) / metersPerPx) / ln(2.0)
            return z.roundToInt().coerceIn(3, 16)
        }

        fun latLonToTile(lat: Double, lon: Double, z: Int): Tile {
            val n = 1 shl z
            val x = ((lon + 180.0) / 360.0 * n).toInt().coerceIn(0, n - 1)
            val latR = Math.toRadians(lat.coerceIn(-85.0511, 85.0511))
            val y = ((1.0 - ln(tan(latR) + 1.0 / cos(latR)) / Math.PI) / 2.0 * n)
                .toInt().coerceIn(0, n - 1)
            return Tile(z, x, y)
        }

        /** [north, west, south, east] bounds of a tile. */
        fun tileBounds(t: Tile): DoubleArray {
            val n = 1 shl t.z
            val west = t.x / n.toDouble() * 360.0 - 180.0
            val east = (t.x + 1) / n.toDouble() * 360.0 - 180.0
            fun yToLat(y: Int): Double =
                Math.toDegrees(atan(sinh(Math.PI * (1 - 2 * y / n.toDouble()))))
            return doubleArrayOf(yToLat(t.y), west, yToLat(t.y + 1), east)
        }

        /** Tile URL for a layer. Both Esri services use the path
         *  /tile/{z}/{y}/{x} (y before x). Streets = World_Street_Map
         *  since 0.9.72 (see the class header: CARTO now needs a key). */
        fun urlFor(layer: String, t: Tile): String = when (layer) {
            LAYER_SAT -> "https://server.arcgisonline.com/ArcGIS/rest/services/" +
                "World_Imagery/MapServer/tile/${t.z}/${t.y}/${t.x}"
            LAYER_RADAR -> "https://mesonet.agron.iastate.edu/cache/tile.py/" +
                "1.0.0/nexrad-n0q/${t.z}/${t.x}/${t.y}.png"
            LAYER_CUSTOM -> customTemplate
                .replace("{z}", t.z.toString())
                .replace("{x}", t.x.toString())
                .replace("{y}", t.y.toString())
            else -> "https://server.arcgisonline.com/ArcGIS/rest/services/" +
                "World_Street_Map/MapServer/tile/${t.z}/${t.y}/${t.x}"
        }

        /** Every tile covering a lat/lon bounds box at zoom [z]. */
        fun tilesIn(north: Double, west: Double, south: Double, east: Double,
                    z: Int): List<Tile> {
            val a = latLonToTile(north, west, z)
            val b = latLonToTile(south, east, z)
            val out = mutableListOf<Tile>()
            for (x in minOf(a.x, b.x)..maxOf(a.x, b.x))
                for (y in minOf(a.y, b.y)..maxOf(a.y, b.y))
                    out.add(Tile(z, x, y))
            return out
        }

        /** ~50 MB disk-cache cap for the whole tiles tree. */
        const val CACHE_CAP_BYTES: Long = 50L * 1024 * 1024
    }

    private fun key(layer: String, t: Tile) = "$layer/${t.z}/${t.x}/${t.y}"

    private fun fileFor(layer: String, t: Tile): File {
        val d = File(appCtx.cacheDir, "tiles/$layer/${t.z}/${t.x}")
        d.mkdirs()
        return File(d, "${t.y}.png")
    }

    /** When each in-memory RADAR tile was fetched (other layers never
     *  expire from memory). */
    private val memFetchedAt = mutableMapOf<String, Long>()

    /** Memory first, then disk, for ONE layer. Null = not cached.
     *  Radar tiles expire: weather older than the TTL is a miss, so
     *  the overlay refetches instead of showing a stale storm. */
    @Synchronized
    fun get(layer: String, t: Tile): Bitmap? {
        val k = key(layer, t)
        val radar = layer == LAYER_RADAR
        mem[k]?.let { b ->
            if (!b.isRecycled) {
                if (!radar) return b
                val at = memFetchedAt[k] ?: 0L
                if (System.currentTimeMillis() - at <= RADAR_TTL_MS) return b
                mem.remove(k); memFetchedAt.remove(k)
            } else { mem.remove(k); memFetchedAt.remove(k) }
        }
        val f = fileFor(layer, t)
        if (radar && f.exists() &&
            System.currentTimeMillis() - f.lastModified() > RADAR_TTL_MS) {
            try { f.delete() } catch (_: Exception) { }
            return null
        }
        if (f.exists()) {
            try {
                BitmapFactory.decodeFile(f.absolutePath)?.let { b ->
                    mem[k] = b
                    if (radar) memFetchedAt[k] = f.lastModified()
                    return b
                }
            } catch (_: Exception) { }
            try { f.delete() } catch (_: Exception) { }
        }
        return null
    }

    /** Queue a network fetch for one tile of [layer] (deduped). Fires
     *  [onTile] on success. */
    fun fetch(layer: String, t: Tile) {
        val k = key(layer, t)
        synchronized(pending) { if (!pending.add(k)) return }
        exec.execute {
            try {
                val bmp = download(urlFor(layer, t), layer, t)
                if (bmp != null) {
                    synchronized(this@Tiles) {
                        mem[k] = bmp
                        if (layer == LAYER_RADAR)
                            memFetchedAt[k] = System.currentTimeMillis()
                    }
                    onTile?.invoke()
                }
            } catch (_: Exception) {
            } finally {
                synchronized(pending) { pending.remove(k) }
            }
        }
    }

    /** True when the tile's FILE is in the disk cache (memory doesn't
     *  count — the Offline Manager reports what's stored). */
    fun isCached(layer: String, t: Tile): Boolean = fileFor(layer, t).exists()

    /** Total bytes in the whole tiles tree. */
    fun cachedBytes(): Long = try {
        val root = File(appCtx.cacheDir, "tiles")
        if (root.exists()) root.walkTopDown().filter { it.isFile }.sumOf { it.length() }
        else 0L
    } catch (_: Exception) { 0L }

    /** Bulk-download every missing tile of [layer] covering a bounds
     *  box across zooms [z0]..[z1] (the Offline Manager's "download
     *  the visible area"). Runs on its own thread; [progress] fires
     *  with (done, total); [done] fires once at the end with the
     *  number of tiles actually fetched. */
    fun downloadRegion(layer: String, north: Double, west: Double,
                       south: Double, east: Double, z0: Int, z1: Int,
                       progress: (Int, Int) -> Unit, done: (Int) -> Unit) {
        Thread({
            var all: List<Tile> = emptyList()
            try {
                all = (z0..z1).flatMap { z -> tilesIn(north, west, south, east, z) }
            } catch (_: Exception) { }
            val total = all.size
            var finished = 0; var fetched = 0
            for (t in all) {
                if (!isCached(layer, t)) {
                    try {
                        if (download(urlFor(layer, t), layer, t) != null) fetched++
                    } catch (_: Exception) { }
                }
                finished++
                if (finished % 20 == 0 || finished == total)
                    progress(finished, total)
            }
            done(fetched)
        }, "outpost-region-dl").start()
    }

    /** Delete the cached tile FILES of [layer] covering a bounds box
     *  across zooms [z0]..[z1] (a downloaded area being removed).
     *  Memory copies are dropped too; tiles are a cache, so anything
     *  still needed simply refetches when online. */
    fun deleteRegion(layer: String, north: Double, west: Double,
                     south: Double, east: Double, z0: Int, z1: Int) {
        Thread({
            try {
                for (z in z0..z1) for (t in tilesIn(north, west, south, east, z)) {
                    try { fileFor(layer, t).delete() } catch (_: Exception) { }
                    synchronized(this@Tiles) {
                        mem.remove(key(layer, t)); memFetchedAt.remove(key(layer, t))
                    }
                }
            } catch (_: Exception) { }
        }, "outpost-region-del").start()
    }

    private fun download(url: String, layer: String, t: Tile): Bitmap? {
        return try {
            val c = URL(url).openConnection() as HttpURLConnection
            c.setRequestProperty("User-Agent", "Outpost Android (OFFGRID TACTIX)")
            c.connectTimeout = 8000
            c.readTimeout = 8000
            c.instanceFollowRedirects = true
            if (c.responseCode != 200) { c.disconnect(); return null }
            val bytes = c.inputStream.readBytes()
            c.disconnect()
            val bmp = BitmapFactory.decodeByteArray(bytes, 0, bytes.size) ?: return null
            try {
                fileFor(layer, t).outputStream().use { it.write(bytes) }
                trimCache()
            } catch (_: Exception) { }
            bmp
        } catch (_: Exception) { null }
    }

    /** Simple eviction: when the tiles tree passes the cap, delete the
     *  oldest-modified tile files until it is back under ~90% of the cap.
     *  Runs on the fetch executor thread after each download. */
    private fun trimCache() {
        try {
            val root = File(appCtx.cacheDir, "tiles")
            if (!root.exists()) return
            val files = root.walkTopDown().filter { it.isFile }.toList()
            var total = files.sumOf { it.length() }
            if (total <= CACHE_CAP_BYTES) return
            val target = CACHE_CAP_BYTES * 9 / 10
            for (f in files.sortedBy { it.lastModified() }) {
                if (total <= target) break
                val len = f.length()
                if (f.delete()) total -= len
            }
        } catch (_: Exception) { }
    }
}
