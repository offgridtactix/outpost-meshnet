package com.offgridtactix.outpost

import android.content.Context
import android.graphics.*
import android.util.AttributeSet
import android.view.GestureDetector
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.View
import kotlin.math.*

/**
 * Offline-first map with three layers (0.9.4): the relative dot PLOT, Esri
 * STREETS tiles, and Esri SATELLITE tiles (both disk-cached for
 * off-grid use). Tile layers use true Web Mercator slippy-map math — the
 * same projection as the console — and every overlay (nodes, waypoints,
 * SOS…) projects through it, so markers sit exactly on the tiles. The dot
 * plot keeps its original equirectangular projection, untouched.
 */
class MapView @JvmOverloads constructor(ctx: Context, attrs: AttributeSet? = null) : View(ctx, attrs) {

    var ownLat: Double? = null
    var ownLon: Double? = null
    /** One-shot focus target (0.9.17, coordinate map links): when set,
     *  BOTH projections center on this point instead of the default
     *  own-position/first-node center, and [focusNum]'s pin gets an
     *  amber highlight ring. Set by the host before the view draws.
     *  0.9.18 (Part 6): the focus is STICKY — it outranks Center Lock
     *  (followOwn) and is only dismissed by the user: a pan drag or
     *  the Center button ([recenter]). [onFocusDismissed] lets the
     *  host clear its own focus record so its per-packet state
     *  re-assertion doesn't resurrect a dismissed focus. */
    var focusLat: Double? = null
    var focusLon: Double? = null
    var focusNum: Long = 0
    /** The connected radio's own node number (0.9.68): when the
     *  YOU marker is drawn, the self node's own pin/plate is NOT
     *  drawn over it — since 0.9.62 the host files the self node's
     *  map copy at the very broadcast position YOU marks, so the
     *  two pins and plates landed on the same pixel and garbled
     *  (field report, 2026-11-17). The node stays in [nodes] —
     *  only its drawing is skipped, never its presence. Set by the
     *  host alongside [nodes]; 0 = no self known. */
    var selfNum: Long = 0
    var onFocusDismissed: (() -> Unit)? = null
    /** Center Lock dismissal (0.9.62): a pan drag turns followOwn
     *  off HERE, and the host clears its persisted map_follow pref
     *  through this callback — applyMapState re-asserts the pref on
     *  every packet and must not resurrect a lock the user took
     *  back with a drag. Same contract as [onFocusDismissed]. */
    var onFollowDismissed: (() -> Unit)? = null

    /** True while a coordinate-link focus is in effect. */
    fun focusActive(): Boolean = focusLat != null && focusLon != null

    /** Dismiss the link focus (user panned, or tapped Center). */
    fun dismissFocus() {
        if (!focusActive() && focusNum == 0L) return
        focusLat = null; focusLon = null; focusNum = 0
        onFocusDismissed?.invoke()
    }
    var nodes: Collection<Overland.MeshNode> = emptyList()
    var waypoints: List<Overland.Waypoint> = emptyList()
    var crumbs: Map<Long, List<Overland.Crumb>> = emptyMap()
    var sos: Overland.SosAlert? = null
    /** Accuracy circle (0.9.10, profile minimap): when set, a
     *  translucent circle of [accRadiusM] meters is drawn around
     *  ([accLat], [accLon]) — a fuzzed position is shown as the area
     *  it claims, never as a fake-exact pin. Drawn on EVERY layer
     *  since 0.9.13 (metersPerPx stays current in Mercator mode via
     *  syncMercScale), so a fuzzed fix is a circle on tiles too. */
    var accLat: Double? = null
    var accLon: Double? = null
    var accRadiusM: Double = 0.0
    var hazards: List<Overland.Hazard> = emptyList()
    var assist: Overland.AssistAlert? = null
    var overdue: Overland.OverdueAlert? = null

    /** Layer: 0 = PLOT (offline dot plot), 1 = STREETS (Esri),
     *  2 = SATELLITE (Esri), 3 = CUSTOM (a user XYZ source, 0.9.14).
     *  Persisted in overland_ui / map_layer. */
    var tileMode = 0

    /** Display name of the custom tile source (mode 3), for labels. */
    var customName: String = "Custom"

    /** Weather radar overlay (0.9.14): NOAA NEXRAD tiles drawn over
     *  the base tile layer. Online only; [radarOpacity] 0f..1f. */
    var radarOn = false
    var radarOpacity = 0.7f
    /** Scale bar unit system (0.9.56): the host sets this from the
     *  user's Display & Units preference on every applyMapState —
     *  true = miles/feet bar, false = km/m bar. The bar shows ONE
     *  system, the user's, like every other distance in the app. */
    var unitsImperial = true

    /** Site Planner coverage estimates (0.9.14), drawn as translucent
     *  circles under the markers. */
    var coverage: List<CoverageCircle> = emptyList()

    /** Expansion map-layer markers (0.9.52, API 2 §5): computed by
     *  the host (MapLayers) per frame state and drawn BETWEEN the
     *  coverage circles and the waypoints — the spec's draw order:
     *  base → coverage → expansion → waypoints → nodes. */
    var expPoints: List<MapLayers.VisiblePoint> = emptyList()
    /** A tap on an expansion marker (single markers open their
     *  callout; clusters zoom). Only consulted when no pick-mode
     *  tap handler is armed. */
    var onExpTap: ((MapLayers.VisiblePoint) -> Unit)? = null
    /** The viewport (region or zoom) changed since the last draw —
     *  the host recomputes expansion markers / loads tiles. */
    var onViewportChanged: (() -> Unit)? = null
    private var lastViewportSig: String? = null

    /** Center on a point and step one zoom in (cluster tap, §5.3). */
    fun zoomToPoint(lat: Double, lon: Double) {
        focusLat = lat; focusLon = lon
        zoomIn()
    }

    /** The expansion marker nearest a tap, within a finger-sized
     *  radius; marks and singles win over clusters on ties. */
    private fun expHit(x: Float, y: Float): MapLayers.VisiblePoint? {
        if (expPoints.isEmpty()) return null
        val rad = 26f * resources.displayMetrics.density
        var best: MapLayers.VisiblePoint? = null
        var bestD = rad
        for (p in expPoints) {
            val pt = project(p.lat, p.lon) ?: continue
            val d = kotlin.math.hypot((pt.first - x).toDouble(),
                (pt.second - y).toDouble()).toFloat()
            if (d <= bestD) { bestD = d; best = p }
        }
        return best
    }

    /** Draw the expansion markers (§5.2): a deep-slate rounded-
     *  square badge with a white camera glyph; muted points at 40%
     *  alpha; user marks as the hollow variant; clusters carry
     *  their count instead of the glyph. */
    private fun drawExpPoints(c: Canvas) {
        if (expPoints.isEmpty()) return
        val d = resources.displayMetrics.density
        val slate = Color.parseColor("#37474F")
        val half = 13f * d
        for (p in expPoints) {
            val pt = project(p.lat, p.lon) ?: continue
            val x = pt.first; val y = pt.second
            if (x < -48 || y < -48 || x > width + 48 || y > height + 48)
                continue
            val alpha = if (p.muted) 102 else 255 // 40% when muted (§5.2)
            val badge = Paint().apply {
                isAntiAlias = true
                if (p.mark) {
                    style = Paint.Style.STROKE; strokeWidth = 2f * d
                    color = slate
                } else { style = Paint.Style.FILL; color = slate }
                this.alpha = alpha
            }
            val rf = android.graphics.RectF(
                x - half, y - half, x + half, y + half)
            c.drawRoundRect(rf, 6f * d, 6f * d, badge)
            if (p.cluster > 1) {
                val tp = Paint().apply {
                    color = Color.WHITE; isAntiAlias = true
                    typeface = Typeface.DEFAULT_BOLD
                    textAlign = Paint.Align.CENTER
                    textSize = (if (p.cluster > 99) 9f else 12f) * d
                    this.alpha = alpha
                }
                val label = if (p.cluster > 999) "999+" else
                    p.cluster.toString()
                c.drawText(label, x,
                    y - (tp.descent() + tp.ascent()) / 2f, tp)
            } else if (p.glyph == "camera") {
                val ink = if (p.mark) slate else Color.WHITE
                val g = Paint().apply {
                    isAntiAlias = true; style = Paint.Style.FILL
                    color = ink; this.alpha = alpha
                }
                // Camera body + viewfinder bump + lens.
                val body = android.graphics.RectF(
                    x - 7.5f * d, y - 2.5f * d, x + 7.5f * d, y + 6f * d)
                c.drawRoundRect(body, 2f * d, 2f * d, g)
                c.drawRect(x - 3f * d, y - 5.5f * d, x + 1.5f * d,
                    y - 2.5f * d, g)
                val lensBg = if (p.mark) Color.WHITE else slate
                val lens = Paint().apply {
                    isAntiAlias = true; style = Paint.Style.FILL
                    color = lensBg; this.alpha = alpha
                }
                c.drawCircle(x, y + 1.75f * d, 3.1f * d, lens)
                c.drawCircle(x, y + 1.75f * d, 1.4f * d, g)
            } else {
                // Generic glyphs (pin/tower/drone/person/dot): a
                // plain dot in the badge ink.
                val ink = if (p.mark) slate else Color.WHITE
                val g = Paint().apply {
                    isAntiAlias = true; style = Paint.Style.FILL
                    color = ink; this.alpha = alpha
                }
                c.drawCircle(x, y, 3.4f * d, g)
            }
        }
    }

    /** Drawn precision circles for fuzzed positions (0.9.14 Filter
     *  Map toggle): the minimap accuracy circle AND a circle around
     *  any node whose reported precision is reduced. */
    var showPrecisionCircles = true

    /** Center-lock (0.9.14): keep the view centered on our own
     *  position as it updates. */
    var followOwn = false

    /** Layer opacities (0.9.14 Layers manager), 0f..1f. */
    var waypointAlpha = 1f
    var hazardAlpha = 1f

    /** One Site Planner coverage estimate: a circle of [radiusM]
     *  meters around a point, in a display [color], [opacity] 0f..1f. */
    data class CoverageCircle(val name: String, val lat: Double, val lon: Double,
                              val radiusM: Double, val color: Int, val opacity: Float,
                              /** Geo-fences (0.9.51): when set, the
                               *  center carries this waypoint category's
                               *  glyph instead of the plain dot — a
                               *  waypoint-anchored fence reads as its
                               *  waypoint with a ring around it. */
                              val glyphCat: String? = null)

    private var metersPerPx = 8.0
    private var panX = 0f
    private var panY = 0f
    private var lastTX = 0f
    private var lastTY = 0f
    private var tileLayerActive = false

    // --- Pinch zoom (0.9.26). Before this, onTouchEvent handled
    // ONLY one-finger pan (ACTION_DOWN / ACTION_MOVE on pointer 0):
    // no ScaleGestureDetector existed anywhere in the view, so a
    // pinch merely dragged the map under the first finger and the
    // scale never changed — pinch was never implemented.
    /** Log2 pinch distance banked toward the next whole tile-zoom
     *  step (slippy zoom is integer-only). */
    private var pinchLog = 0.0
    private val scaleDet = ScaleGestureDetector(ctx,
        object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
            override fun onScaleBegin(d: ScaleGestureDetector): Boolean {
                pinchLog = 0.0
                return true
            }
            override fun onScale(d: ScaleGestureDetector): Boolean {
                onPinch(d.focusX, d.focusY, d.scaleFactor.toDouble())
                return true
            }
        })
    /** Host hooks (0.9.37): long-press and (pick-mode) single-tap
     *  points, reported as lat/lon — the host opens its point menu /
     *  completes a Pick on Map. Unset = the gestures keep their
     *  plain meanings. The full map's host sets them; the profile
     *  minimap leaves both unset. */
    var onLongPressAt: ((lat: Double, lon: Double) -> Unit)? = null
    var onTapAt: ((lat: Double, lon: Double) -> Unit)? = null
    /** 0.9.86 (owner rule): a tap on a node's pin or its name plate
     *  opens that node's page — supplied by the host. */
    var onNodeTap: ((Long) -> Unit)? = null
    /** Hit rects (pin + label plate) per node, rebuilt every draw. */
    private val nodeHitRects = mutableListOf<Pair<Long, RectF>>()
    /** Host hooks (0.9.40): node label text and node label BACKING
     *  color, supplied by the host so map labels use the very same
     *  name form (Long/Short Name setting) and the very same badge
     *  computation as the node cards — one system, no separate map
     *  picker. nodeBadge returns (background, text) colors. Unset =
     *  plain displayName() labels with no backing. */
    var nodeLabel: ((Overland.MeshNode) -> String)? = null
    var nodeBadge: ((Overland.MeshNode) -> Pair<Int, Int>)? = null

    private val tapDet = GestureDetector(ctx,
        object : GestureDetector.SimpleOnGestureListener() {
            override fun onDoubleTap(e: MotionEvent): Boolean {
                stepZoomAt(e.x, e.y, +1)
                return true
            }
            override fun onLongPress(e: MotionEvent) {
                val cb = onLongPressAt ?: return
                val p = unproject(e.x, e.y) ?: return
                cb(p.first, p.second)
            }
            override fun onSingleTapConfirmed(e: MotionEvent): Boolean {
                val cb = onTapAt
                if (cb == null) {
                    // 0.9.86: no pick armed — a node pin or name
                    // plate under the tap takes it (opens the node's
                    // page); expansion markers next (§5.4 callout /
                    // cluster zoom), as before.
                    for (i in nodeHitRects.indices.reversed()) {
                        val (num, r) = nodeHitRects[i]
                        if (r.contains(e.x, e.y)) {
                            onNodeTap?.invoke(num) ?: return false
                            return true
                        }
                    }
                    val hit = expHit(e.x, e.y) ?: return false
                    onExpTap?.invoke(hit) ?: return false
                    return true
                }
                val p = unproject(e.x, e.y) ?: return false
                cb(p.first, p.second)
                return true
            }
        })

    // --- Web Mercator state for the tile layers (plot mode never reads it).
    // mercZoom < 0 = not fitted yet; the first tile-mode draw fits the view
    // to the markers. Pan reuses panX/panY (screen px, content follows the
    // finger, same feel as the plot).
    private var mercZoom = -1
    private var mercCenterLat = 0.0
    private var mercCenterLon = 0.0

    init {
        try {
            val prefs = context.getSharedPreferences("overland_ui", Context.MODE_PRIVATE)
            tileMode = prefs.getInt("map_layer", 0).coerceIn(0, 3)
            Tiles.customTemplate = prefs.getString("custom_tile_template", "") ?: ""
            customName = prefs.getString("custom_tile_name", "Custom") ?: "Custom"
            if (tileMode == 3 && Tiles.customTemplate.isBlank()) tileMode = 1
        } catch (_: Exception) { }
    }

    /** The current base tile layer's id (Tiles.LAYER_*), for the
     *  Offline Manager. */
    fun baseLayerId(): String = tileLayer()

    private fun tileLayer(): String = when (tileMode) {
        2 -> Tiles.LAYER_SAT
        3 -> if (Tiles.customTemplate.isNotBlank()) Tiles.LAYER_CUSTOM
             else Tiles.LAYER_STREETS
        else -> Tiles.LAYER_STREETS
    }

    private val tiles = Tiles(ctx).apply { onTile = { postInvalidate() } }

    // Theme-aware paints (read MainActivity palette at construction; views are
    // rebuilt on every tab switch, and recreate() rebuilds everything on toggle).
    private val bg = Paint().apply { color = MainActivity.BG }
    private val gridP = Paint().apply { color = MainActivity.PANEL; style = Paint.Style.STROKE; strokeWidth = 1f }
    private val nodeP = Paint().apply { color = MainActivity.AMBER; style = Paint.Style.FILL }
    private val ownP = Paint().apply { color = MainActivity.GREEN; style = Paint.Style.FILL }
    private val wpGenP = Paint().apply { color = MainActivity.CYAN; style = Paint.Style.FILL }
    private val wpCampP = Paint().apply { color = MainActivity.GREEN; style = Paint.Style.FILL }
    private val wpWaterP = Paint().apply { color = Color.parseColor("#4aa3ff"); style = Paint.Style.FILL }
    private val wpFuelP = Paint().apply { color = Color.parseColor("#ff9800"); style = Paint.Style.FILL }
    private val wpViewP = Paint().apply { color = Color.parseColor("#ce93d8"); style = Paint.Style.FILL }
    private val wpHazP = Paint().apply { color = MainActivity.RED; style = Paint.Style.FILL }
    private val crumbP = Paint().apply { color = MainActivity.AMBER; style = Paint.Style.STROKE; strokeWidth = 3f; alpha = 160 }
    private val sosP = Paint().apply { color = Color.RED; style = Paint.Style.FILL }
    private val hazP1 = Paint().apply { color = Color.parseColor("#ffee58"); style = Paint.Style.FILL }
    private val hazP2 = Paint().apply { color = Color.parseColor("#ff9800"); style = Paint.Style.FILL }
    private val hazP3 = Paint().apply { color = Color.parseColor("#ff5252"); style = Paint.Style.FILL }
    private val assistP = Paint().apply { color = MainActivity.AMBER; style = Paint.Style.FILL }
    private val overdueP = Paint().apply { color = Color.parseColor("#ce93d8"); style = Paint.Style.FILL }
    private val tileP = Paint().apply { isFilterBitmap = true }
    private val labelP = Paint().apply { color = MainActivity.TEXT; textSize = 30f; isAntiAlias = true }
    private val subP = Paint().apply { color = MainActivity.DIM; textSize = 24f; isAntiAlias = true }

    /** Offline Manager (0.9.14): download the visible region's tiles
     *  for the CURRENT base layer, zooms [currentZoom]..+2. */
    fun downloadVisibleArea(progress: (Int, Int) -> Unit, done: (Int) -> Unit) {
        val r = visibleRegion() ?: run { done(0); return }
        val z = currentZoom()
        tiles.downloadRegion(tileLayer(), r[0], r[1], r[2], r[3],
            z, min(18, z + 2), progress, done)
    }

    /** Offline Manager: delete one downloaded area's tile files. */
    fun deleteAreaTiles(layer: String, n: Double, w: Double, s: Double,
                        e: Double, z0: Int, z1: Int) =
        tiles.deleteRegion(layer, n, w, s, e, z0, z1)

    /** Total bytes in the tile cache (Offline Manager display). */
    fun tileCacheBytes(): Long = tiles.cachedBytes()

    fun zoomIn() {
        if (tileMode != 0) {
            // 0.9.70: fit FIRST when unfitted, then step — the old
            // code assigned a bare zoom (15) while the center still
            // sat at the 0,0 default, stranding the view in the
            // Atlantic on "Map data not yet available" tiles until a
            // recenter. stepZoomAt (pinch) already had this
            // discipline; the buttons now match it. If nothing can
            // be fitted (no points yet), the tap is a no-op, exactly
            // as the draw path treats an unfittable view.
            if (mercZoom < 0) fitMercator()
            if (mercZoom >= 0) {
                mercZoom = min(18, mercZoom + 1)
                syncMercScale()
            }
        } else metersPerPx = max(1.0, metersPerPx / 1.5)
        invalidate()
    }
    fun zoomOut() {
        if (tileMode != 0) {
            if (mercZoom < 0) fitMercator()
            if (mercZoom >= 0) {
                mercZoom = max(3, mercZoom - 1)
                syncMercScale()
            }
        } else metersPerPx = min(500.0, metersPerPx * 1.5)
        invalidate()
    }
    fun recenter() {
        // The Center button is an explicit user recenter — it
        // dismisses a link focus (0.9.18, Part 6), after which the
        // normal own-position/markers centering (and Center Lock,
        // if on) applies again.
        dismissFocus()
        panX = 0f; panY = 0f
        if (tileMode != 0) mercZoom = -1 // refit to markers on next draw
        invalidate()
    }

    /** Unproject a screen point to lat/lon under the CURRENT view
     *  state (either projection); null when the view has no center. */
    private fun unproject(sx: Float, sy: Float): Pair<Double, Double>? {
        if (width == 0 || height == 0) return null
        if (tileMode != 0) {
            if (mercZoom < 0) fitMercator()
            if (mercZoom < 0) return null
            val (cx, cy) = worldPx(mercCenterLat, mercCenterLon, mercZoom)
            val wx = cx - width / 2.0 - panX + sx
            val wy = cy - height / 2.0 - panY + sy
            val s = worldSize(mercZoom)
            val lon = wx / s * 360.0 - 180.0
            val lat = Math.toDegrees(atan(sinh(Math.PI * (1 - 2 * wy / s))))
            return lat to lon
        }
        val (clat, clon) = center() ?: return null
        val mPerDegLat = 111320.0
        val mPerDegLon = 111320.0 * cos(Math.toRadians(clat))
        val lon = clon + (sx - width / 2f - panX) * metersPerPx / mPerDegLon
        val lat = clat - (sy - height / 2f - panY) * metersPerPx / mPerDegLat
        return lat to lon
    }

    /** Reposition the view so [lat]/[lon] sits exactly under screen
     *  point (sx, sy) — the gesture anchor: the map point under the
     *  fingers stays under the fingers across a scale change. Tile
     *  mode solves for pan (the Mercator center itself is fixed);
     *  the plot adjusts pan against its live center. */
    private fun anchorAt(lat: Double, lon: Double, sx: Float, sy: Float) {
        if (tileMode != 0) {
            if (mercZoom < 0) return
            val (cx, cy) = worldPx(mercCenterLat, mercCenterLon, mercZoom)
            val (wx, wy) = worldPx(lat, lon, mercZoom)
            panX = (cx - width / 2.0 - (wx - sx)).toFloat()
            panY = (cy - height / 2.0 - (wy - sy)).toFloat()
        } else {
            val (clat, clon) = center() ?: return
            val mPerDegLat = 111320.0
            val mPerDegLon = 111320.0 * cos(Math.toRadians(clat))
            panX = (sx - width / 2f -
                (lon - clon) * mPerDegLon / metersPerPx).toFloat()
            panY = (sy - height / 2f +
                (lat - clat) * mPerDegLat / metersPerPx).toFloat()
        }
    }

    /** One zoom step — the same step and clamp as the + / minus
     *  buttons — anchored at a screen point. */
    private fun stepZoomAt(sx: Float, sy: Float, dir: Int) {
        val anchor = unproject(sx, sy)
        if (tileMode != 0) {
            if (mercZoom < 0) fitMercator()
            if (mercZoom < 0) return
            val nz = (mercZoom + dir).coerceIn(3, 18)
            if (nz == mercZoom) return
            mercZoom = nz
            syncMercScale()
        } else {
            metersPerPx = if (dir > 0) max(1.0, metersPerPx / 1.5)
                          else min(500.0, metersPerPx * 1.5)
        }
        if (anchor != null) anchorAt(anchor.first, anchor.second, sx, sy)
        invalidate()
    }

    /** Continuous pinch input from the ScaleGestureDetector. */
    private fun onPinch(fx: Float, fy: Float, factor: Double) {
        if (factor <= 0.0 || factor == 1.0) return
        if (tileMode != 0) {
            // Slippy zoom is integer-only: bank the pinch in log2
            // and spend a whole zoom level per half-step (sqrt 2) of
            // finger travel, re-anchored at the focal point on
            // every step so the zoom tracks the fingers.
            pinchLog += ln(factor) / ln(2.0)
            while (pinchLog >= 0.5) { stepZoomAt(fx, fy, +1); pinchLog -= 1.0 }
            while (pinchLog <= -0.5) { stepZoomAt(fx, fy, -1); pinchLog += 1.0 }
        } else {
            val anchor = unproject(fx, fy)
            metersPerPx = (metersPerPx / factor).coerceIn(1.0, 500.0)
            if (anchor != null) anchorAt(anchor.first, anchor.second, fx, fy)
            invalidate()
        }
    }

    /** Set the layer directly (0.9.14 Map Style menu), persisted. */
    fun applyTileMode(m: Int) {
        tileMode = m.coerceIn(0, 3)
        try {
            context.getSharedPreferences("overland_ui", Context.MODE_PRIVATE)
                .edit().putInt("map_layer", tileMode).apply()
        } catch (_: Exception) { }
        if (tileMode != 0) mercZoom = -1 // refit on the new layer
        invalidate()
    }

    fun cycleTileMode(): String {
        val modes = if (Tiles.customTemplate.isNotBlank())
            listOf(0, 1, 2, 3) else listOf(0, 1, 2)
        val i = modes.indexOf(tileMode)
        applyTileMode(modes[(i + 1) % modes.size])
        return tileModeLabel()
    }
    fun tileModeLabel(): String = when (tileMode) {
        1 -> "STREETS"
        2 -> "SAT"
        3 -> customName.uppercase()
        else -> "PLOT"
    }

    /** The view's current center (lat, lon): the Mercator center on
     *  tile layers (fitting first if needed), the plot center else. */
    fun centerLatLon(): Pair<Double, Double>? {
        if (tileMode != 0) {
            if (mercZoom < 0) fitMercator()
            if (mercZoom >= 0) return mercCenterLat to mercCenterLon
        }
        return center()
    }

    /** Zoom the Offline Manager works at: the Mercator zoom on tile
     *  layers, the equivalent slippy zoom of the plot scale else. */
    fun currentZoom(): Int {
        if (tileMode != 0) {
            if (mercZoom < 0) fitMercator()
            return if (mercZoom >= 0) mercZoom else 14
        }
        val c = center() ?: return 12
        return Tiles.zoomFor(metersPerPx, c.first)
    }

    /** [north, west, south, east] currently on screen, or null when
     *  there is nothing to locate the view with. */
    fun visibleRegion(): DoubleArray? {
        if (width == 0 || height == 0) return null
        if (tileMode != 0 && mercZoom >= 0) {
            val z = mercZoom
            val s = worldSize(z)
            val (cx, cy) = worldPx(mercCenterLat, mercCenterLon, z)
            val tlX = cx - width / 2.0 - panX
            val tlY = cy - height / 2.0 - panY
            fun lonOf(x: Double) = x / s * 360.0 - 180.0
            fun latOf(y: Double) =
                Math.toDegrees(atan(sinh(Math.PI * (1 - 2 * y / s))))
            return doubleArrayOf(latOf(tlY), lonOf(tlX),
                latOf(tlY + height), lonOf(tlX + width))
        }
        val (clat, clon) = center() ?: return null
        val dLat = (height / 2.0 * metersPerPx) / 111320.0
        val dLon = (width / 2.0 * metersPerPx) /
            (111320.0 * cos(Math.toRadians(clat)).coerceAtLeast(0.01))
        return doubleArrayOf(clat + dLat, clon - dLon, clat - dLat, clon + dLon)
    }

    // ---------- Web Mercator (slippy map) ----------

    private fun worldSize(z: Int): Double = 256.0 * (1 shl z)

    private fun worldPx(lat: Double, lon: Double, z: Int): Pair<Double, Double> {
        val s = worldSize(z)
        val x = (lon + 180.0) / 360.0 * s
        val latR = Math.toRadians(lat.coerceIn(-85.0511, 85.0511))
        val y = (1.0 - ln(tan(latR) + 1.0 / cos(latR)) / Math.PI) / 2.0 * s
        return x to y
    }

    /** Keep the scale bar honest while a tile layer is up. */
    private fun syncMercScale() {
        if (mercZoom >= 0)
            metersPerPx = 156543.03392 * cos(Math.toRadians(mercCenterLat)) / (1 shl mercZoom)
    }

    /** Fit the tile view to every positioned marker (own + nodes +
     *  waypoints). Sets the center always; sets the zoom only when the
     *  user hasn't stepped it explicitly (mercZoom < 0). */
    private fun fitMercator() {
        val pts = mutableListOf<Pair<Double, Double>>()
        ownLat?.let { la -> ownLon?.let { lo -> pts.add(la to lo) } }
        nodes.forEach { n -> if (n.lat != null && n.lon != null) pts.add(n.lat!! to n.lon!!) }
        waypoints.forEach { w -> pts.add(w.lat to w.lon) }
        if (width == 0 || height == 0) return
        if (pts.isEmpty()) {
            // 0.9.71 (Home minimap): a focus with NO points at all —
            // the host's last known center, before any position is
            // known — still fits: center on the focus at the
            // single-point zoom instead of leaving the view
            // unfitted (mercZoom < 0 would draw the bare grid
            // forever, the unfitted-state trap). Without a focus
            // there is genuinely nothing to locate the view with.
            val fa = focusLat; val fo = focusLon
            if (fa != null && fo != null) {
                mercCenterLat = fa; mercCenterLon = fo
                if (mercZoom < 0) mercZoom = 14
                panX = 0f; panY = 0f
                syncMercScale()
            }
            return
        }
        mercCenterLat = (pts.minOf { it.first } + pts.maxOf { it.first }) / 2
        mercCenterLon = (pts.minOf { it.second } + pts.maxOf { it.second }) / 2
        // 0.9.17: a focus target wins the center. 0.9.18 (Part 6):
        // it also wins the ZOOM — fitting the whole fleet (own
        // position included) framed the map around everywhere the
        // mesh reaches instead of the tapped node; a link focus
        // lands at the single-point street-level zoom instead.
        val fa = focusLat; val fo = focusLon
        if (fa != null && fo != null) {
            mercCenterLat = fa; mercCenterLon = fo
            if (mercZoom < 0) mercZoom = 14
        }
        if (mercZoom < 0) {
            var z = 14
            if (pts.size > 1) {
                z = 3
                for (cand in 18 downTo 3) {
                    val xs = pts.map { worldPx(it.first, it.second, cand).first }
                    val ys = pts.map { worldPx(it.first, it.second, cand).second }
                    if ((xs.max() - xs.min()) <= width - 48 &&
                        (ys.max() - ys.min()) <= height - 48) { z = cand; break }
                }
            }
            mercZoom = z
        }
        panX = 0f; panY = 0f
        syncMercScale()
    }

    /** Project through Web Mercator (tile layers). */
    private fun mercProject(lat: Double, lon: Double): Pair<Float, Float>? {
        if (mercZoom < 0 || width == 0) return null
        val (cx, cy) = worldPx(mercCenterLat, mercCenterLon, mercZoom)
        val tlX = cx - width / 2.0 - panX
        val tlY = cy - height / 2.0 - panY
        val (x, y) = worldPx(lat, lon, mercZoom)
        return (x - tlX).toFloat() to (y - tlY).toFloat()
    }

    private fun center(): Pair<Double, Double>? {
        // 0.9.17: a focus target (coordinate map link) centers first.
        val fa = focusLat; val fo = focusLon
        if (fa != null && fo != null) return fa to fo
        ownLat?.let { la -> ownLon?.let { lo -> return la to lo } }
        val n = nodes.firstOrNull { it.lat != null && it.lon != null }
        n?.let { return it.lat!! to it.lon!! }
        val w = waypoints.firstOrNull()
        w?.let { return it.lat to it.lon }
        return null
    }

    /** Project lat/lon to view pixels. Tile layers project through Web
     *  Mercator (identical math to the tile grid beneath the markers);
     *  the dot plot keeps its equirectangular projection. */
    fun project(lat: Double, lon: Double): Pair<Float, Float>? {
        if (tileMode != 0) mercProject(lat, lon)?.let { return it }
        val (clat, clon) = center() ?: return null
        val mPerDegLat = 111320.0
        val mPerDegLon = 111320.0 * cos(Math.toRadians(clat))
        val dx = (lon - clon) * mPerDegLon / metersPerPx
        val dy = -(lat - clat) * mPerDegLat / metersPerPx
        return (width / 2f + dx.toFloat() + panX) to (height / 2f + dy.toFloat() + panY)
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        // 0.9.26: the gesture detectors are fed first (pinch zoom +
        // double-tap). The one-finger pan below stands down while a
        // pinch is in progress, and when one finger lifts mid-pinch
        // the pan anchor resets to the remaining finger, so the
        // view doesn't jump. Pinch deliberately does NOT dismiss a
        // link focus — it zooms the framed area; a pan drag is the
        // dismiss gesture (0.9.18, Part 6, unchanged below).
        scaleDet.onTouchEvent(e)
        tapDet.onTouchEvent(e)
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                lastTX = e.x; lastTY = e.y
                // 0.9.40: claim the gesture from the FIRST finger
                // down, not just the second (ACTION_POINTER_DOWN).
                // With the claim only on the second finger, a
                // one-finger north/south drag was intercepted by the
                // scrolling ancestor (the map sits in scrollable
                // pages) and the pan never happened — the map pan
                // bug field-reported 2026-10-28.
                parent?.requestDisallowInterceptTouchEvent(true)
            }
            MotionEvent.ACTION_POINTER_DOWN ->
                // Two fingers own the gesture from here: keep any
                // scrolling ancestor (the profile page around the
                // minimap) from stealing the stream mid-pinch.
                parent?.requestDisallowInterceptTouchEvent(true)
            MotionEvent.ACTION_MOVE -> {
                if (e.pointerCount == 1 && !scaleDet.isInProgress) {
                    // 0.9.18 (Part 6): a pan drag is the user taking
                    // the map back — it dismisses a link focus, so
                    // nothing (Center Lock included) may re-center
                    // afterwards.
                    if (focusActive() && (e.x != lastTX || e.y != lastTY))
                        dismissFocus()
                    // 0.9.62: the "Center Lock included" half of the
                    // 0.9.18 rule was never implemented — followOwn
                    // stayed on, and onDraw's center-lock block
                    // zeroed panX/panY on EVERY frame, so a drag
                    // moved nothing at all (field report: pan dead,
                    // zoom buttons fine — they change mercZoom,
                    // which the lock block doesn't undo). A real
                    // drag now disengages the lock itself, and the
                    // host clears the persisted pref via
                    // onFollowDismissed so the lock stays off.
                    if (followOwn && (e.x != lastTX || e.y != lastTY)) {
                        followOwn = false
                        onFollowDismissed?.invoke()
                    }
                    panX += e.x - lastTX; panY += e.y - lastTY
                    lastTX = e.x; lastTY = e.y; invalidate()
                }
            }
            MotionEvent.ACTION_POINTER_UP -> {
                // One finger remains: re-anchor the pan on it.
                val remain = if (e.actionIndex == 0) 1 else 0
                if (remain < e.pointerCount) {
                    lastTX = e.getX(remain); lastTY = e.getY(remain)
                }
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL ->
                parent?.requestDisallowInterceptTouchEvent(false)
        }
        return true
    }

    /** Draw the tile layer in true slippy-map space: the visible tile
     *  range comes straight from the view's top-left world pixel, tiles
     *  are drawn at their exact world positions (x wraps at the
     *  antimeridian), and the markers — projected with the same math in
     *  [mercProject] — land on them. Returns true if any tile was drawn;
     *  false leaves the dot grid up for this frame while tiles fetch. */
    private fun drawTiles(c: Canvas): Boolean {
        if (mercZoom < 0 || width == 0) return false
        val layer = tileLayer()
        val z = mercZoom
        val n = 1 shl z
        val (cx, cy) = worldPx(mercCenterLat, mercCenterLon, z)
        val tlX = cx - width / 2.0 - panX
        val tlY = cy - height / 2.0 - panY
        val tx0 = floor(tlX / 256.0).toInt()
        val tx1 = floor((tlX + width) / 256.0).toInt()
        val ty0 = floor(tlY / 256.0).toInt().coerceIn(0, n - 1)
        val ty1 = floor((tlY + height) / 256.0).toInt().coerceIn(0, n - 1)
        if ((tx1 - tx0 + 1) * (ty1 - ty0 + 1) > 80) return false // too zoomed out
        var drawn = false
        val missing = mutableListOf<Tiles.Tile>()
        for (tx in tx0..tx1) for (ty in ty0..ty1) {
            val wrappedX = ((tx % n) + n) % n
            val t = Tiles.Tile(z, wrappedX, ty)
            val bmp = tiles.get(layer, t)
            if (bmp != null && !bmp.isRecycled) {
                val dx = (tx * 256.0 - tlX).toFloat()
                val dy = (ty * 256.0 - tlY).toFloat()
                c.drawBitmap(bmp, null, RectF(dx, dy, dx + 256f, dy + 256f), tileP)
                drawn = true
            } else missing.add(t)
        }
        // Fetch a bounded batch of what's missing (deduped inside Tiles).
        missing.take(24).forEach { tiles.fetch(layer, it) }
        // Weather radar overlay (0.9.14): the same tile range from the
        // NEXRAD layer, blended at the user's opacity. Online only —
        // a miss just stays transparent until the fetch lands.
        if (drawn && radarOn) {
            val alphaWas = tileP.alpha
            tileP.alpha = (radarOpacity.coerceIn(0f, 1f) * 255).toInt()
            val rMissing = mutableListOf<Tiles.Tile>()
            for (tx in tx0..tx1) for (ty in ty0..ty1) {
                val wrappedX = ((tx % n) + n) % n
                val t = Tiles.Tile(z, wrappedX, ty)
                val bmp = tiles.get(Tiles.LAYER_RADAR, t)
                if (bmp != null && !bmp.isRecycled) {
                    val dx = (tx * 256.0 - tlX).toFloat()
                    val dy = (ty * 256.0 - tlY).toFloat()
                    c.drawBitmap(bmp, null, RectF(dx, dy, dx + 256f, dy + 256f), tileP)
                } else rMissing.add(t)
            }
            tileP.alpha = alphaWas
            rMissing.take(24).forEach { tiles.fetch(Tiles.LAYER_RADAR, it) }
        }
        return drawn
    }

    private fun drawDotGrid(c: Canvas) {
        val stepPx = (100 / metersPerPx).toFloat().coerceAtLeast(40f)
        var x = (width / 2f + panX) % stepPx
        while (x < width) { c.drawLine(x, 0f, x, height.toFloat(), gridP); x += stepPx }
        var y = (height / 2f + panY) % stepPx
        while (y < height) { c.drawLine(0f, y, width.toFloat(), y, gridP); y += stepPx }
    }

    /** Category glyph per waypoint CAT. */
    private fun drawWaypointGlyph(c: Canvas, x: Float, y: Float, cat: String) {
        val s = 13f
        when (cat) {
            "CAMP" -> { // tent
                val p = Path().apply {
                    moveTo(x, y - s); lineTo(x - s, y + s); lineTo(x + s, y + s); close()
                }
                c.drawPath(p, wpCampP)
            }
            "WATER" -> { // droplet
                c.drawCircle(x, y + s * 0.25f, s * 0.72f, wpWaterP)
                val p = Path().apply {
                    moveTo(x, y - s); lineTo(x - s * 0.55f, y - s * 0.05f)
                    lineTo(x + s * 0.55f, y - s * 0.05f); close()
                }
                c.drawPath(p, wpWaterP)
            }
            "FUEL" -> { // canister
                c.drawRoundRect(RectF(x - s * 0.7f, y - s * 0.7f, x + s * 0.7f, y + s * 0.7f),
                    4f, 4f, wpFuelP)
            }
            "VIEW" -> { // viewpoint: ring + dot
                c.drawCircle(x, y, s * 0.8f, wpViewP.apply { style = Paint.Style.STROKE; strokeWidth = 4f })
                wpViewP.style = Paint.Style.FILL
                c.drawCircle(x, y, s * 0.3f, wpViewP)
            }
            "HAZ" -> { // small warning diamond
                val p = Path().apply {
                    moveTo(x, y - s); lineTo(x + s, y); lineTo(x, y + s); lineTo(x - s, y); close()
                }
                c.drawPath(p, wpHazP)
            }
            else -> { // GEN: cyan triangle (legacy look)
                val p = Path().apply {
                    moveTo(x, y - s); lineTo(x - s, y + s); lineTo(x + s, y + s); close()
                }
                c.drawPath(p, wpGenP)
            }
        }
    }

    /** Draw a marker label beside its marker, clamped on-screen
     *  (0.9.13): labels used to run off the right edge and clip
     *  mid-word — when the text would cross the view's right edge it
     *  flips to the marker's left side instead. [sub] rides one line
     *  under the main label. */
    private val labelBgP = Paint().apply { style = Paint.Style.FILL; isAntiAlias = true }

    /** The app's badge-contrast rule (MainActivity.colorIsDark):
     *  luminance under 140 reads as dark, so its plate takes white
     *  text; anything lighter takes black. */
    private fun colorIsDark(color: Int): Boolean {
        val lum = 0.299 * Color.red(color) + 0.587 * Color.green(color) +
            0.114 * Color.blue(color)
        return lum < 140
    }

    private fun drawLabel(c: Canvas, text: String, mx: Float, y: Float,
                          sub: String? = null, subDy: Float = 28f,
                          gap: Float = 18f,
                          backing: Pair<Int, Int>? = null,
                          centered: Boolean = false) {
        // 0.9.86 (owner rule): point titles (nodes, waypoints, YOU,
        // fence names) sit directly above their point, CENTERED on
        // it — clamped just enough to stay fully on-screen at the
        // map's edges. Other labels keep the side placement.
        val tw0 = labelP.measureText(text)
        val sw0 = sub?.let { subP.measureText(it) } ?: 0f
        val w = max(tw0, sw0)
        var tx = if (centered) mx - w / 2f else mx + gap
        if (!centered && tx + w > width - 6f)
            tx = (mx - gap - w).coerceAtLeast(4f)
        if (centered) {
            if (tx < 4f) tx = 4f
            if (tx + w > width - 4f) tx = (width - 4f - w).coerceAtLeast(4f)
        }
        // 0.9.40: a node label backed by its badge color — a rounded
        // plate in the badge's color behind the name, the name in
        // the badge's own contrast color (white on dark, black on
        // light, the colorIsDark rule). The sub-line keeps its dim
        // style below the plate.
        if (backing != null) {
            val tw = labelP.measureText(text)
            labelBgP.color = backing.first
            val padX = 8f; val top = y - labelP.textSize - 4f
            val bot = y + 7f
            if (centered) {
                c.drawRoundRect(tx - padX, top, tx + w + padX, bot,
                    7f, 7f, labelBgP)
                val prev = labelP.color
                labelP.color = backing.second
                c.drawText(text, tx + (w - tw) / 2f, y, labelP)
                labelP.color = prev
            } else {
                c.drawRoundRect(tx - padX, top, tx + tw + padX, bot, 7f, 7f, labelBgP)
                val prev = labelP.color
                labelP.color = backing.second
                c.drawText(text, tx, y, labelP)
                labelP.color = prev
            }
        } else {
            c.drawText(text, if (centered) tx + (w - tw0) / 2f else tx,
                y, labelP)
        }
        if (sub != null) c.drawText(sub,
            if (centered) tx + (w - sw0) / 2f else tx, y + subDy, subP)
    }

    /** The screen rect a label drawn at (mx, y) will occupy,
     *  mirroring drawLabel's placement (gap 18f, right-edge flip,
     *  plate padding). Approximate by design — it exists so two
     *  plates can keep off each other, not to measure text. */
    private fun plateRect(mx: Float, y: Float, text: String,
                          sub: String?,
                          centered: Boolean = false): RectF {
        val w = max(labelP.measureText(text),
            sub?.let { subP.measureText(it) } ?: 0f)
        var tx = if (centered) mx - w / 2f else mx + 18f
        if (!centered && tx + w > width - 6f)
            tx = (mx - 18f - w).coerceAtLeast(4f)
        if (centered) {
            if (tx < 4f) tx = 4f
            if (tx + w > width - 4f) tx = (width - 4f - w).coerceAtLeast(4f)
        }
        val bot = y + 7f + (sub?.let { 28f + 6f } ?: 0f)
        return RectF(tx - 8f, y - labelP.textSize - 4f, tx + w + 8f, bot)
    }

    /** Plate-collision staggering (0.9.68): returns the label's y,
     *  stepped downward until its plate clears every plate already
     *  in [placed] (which it then joins). Two radios standing
     *  together project to the same point; without this their name
     *  plates print on top of each other and neither can be read.
     *  The pin never moves — only the plate steps down. */
    private fun staggeredY(placed: MutableList<RectF>, mx: Float,
                           y0: Float, text: String, sub: String?,
                           centered: Boolean = false): Float {
        var y = y0
        var r = plateRect(mx, y, text, sub, centered)
        var tries = 0
        while (tries < 5 && placed.any { RectF.intersects(it, r) }) {
            y += 44f; r = plateRect(mx, y, text, sub, centered); tries++
        }
        placed.add(r)
        return y
    }

    override fun onDraw(c: Canvas) {
        super.onDraw(c)
        c.drawRect(0f, 0f, width.toFloat(), height.toFloat(), bg)

        // Center-lock: our own position is the center, every frame —
        // EXCEPT while a coordinate-link focus is in effect (0.9.18,
        // Part 6): this block was the one place own position beat a
        // link focus — with Center Lock on it re-centered on the
        // phone's position on EVERY frame (fed by the GPS watcher's
        // invalidate), so a tapped node's map opened on ourselves.
        if (followOwn && tileMode != 0 && !focusActive()) {
            val la = ownLat; val lo = ownLon
            if (la != null && lo != null) {
                mercCenterLat = la; mercCenterLon = lo
                panX = 0f; panY = 0f
                if (mercZoom < 0) mercZoom = 14
                syncMercScale()
            }
        }

        val wantTiles = tileMode != 0 && center() != null
        if (wantTiles && mercZoom < 0) fitMercator()
        tileLayerActive = if (wantTiles) drawTiles(c) else false
        if (!tileLayerActive) drawDotGrid(c)

        // Site Planner coverage estimates (0.9.14): translucent
        // circles under everything else the map claims.
        // 0.9.86: ONE plate registry for the whole frame — fence and
        // coverage plates register here, so node, waypoint, and YOU
        // labels stagger clear of them. (The fence plate used to be
        // invisible to the collision system and labels landed on it
        // — the "Ruby Perimeter" overlap, 2026-11-28.)
        val placedPlates = mutableListOf<RectF>()
        for (cv in coverage) {
            val pt = project(cv.lat, cv.lon) ?: continue
            val rPx = (cv.radiusM / metersPerPx).toFloat()
            if (rPx < 4f) continue
            val fill = Paint().apply {
                color = cv.color; style = Paint.Style.FILL
                alpha = (cv.opacity.coerceIn(0f, 1f) * 70).toInt()
            }
            val ring = Paint().apply {
                color = cv.color; style = Paint.Style.STROKE; strokeWidth = 2.5f
                alpha = (cv.opacity.coerceIn(0f, 1f) * 200).toInt()
            }
            c.drawCircle(pt.first, pt.second, rPx, fill)
            c.drawCircle(pt.first, pt.second, rPx, ring)
            if (cv.glyphCat != null)
                drawWaypointGlyph(c, pt.first, pt.second, cv.glyphCat)
            else
                c.drawCircle(pt.first, pt.second, 4f, ring)
            // 0.9.74: the coverage name gets the node labels'
            // badge-plate treatment (0.9.40) — a plate in the
            // circle's own color with its contrast color as the
            // text. Bare text in the ring color was unreadable
            // over map imagery (field report, 2026-11-19: the
            // "Ruby Perimeter" fence label). Site Planner coverage
            // labels share this loop and gain plates too.
            drawLabel(c, cv.name, pt.first, pt.second - rPx - 4f,
                backing = Pair(cv.color,
                    if (colorIsDark(cv.color)) Color.WHITE
                    else Color.BLACK), centered = true)
            placedPlates.add(plateRect(pt.first, pt.second - rPx - 4f,
                cv.name, null, centered = true))
        }

        // Expansion map layers (0.9.52, §5): above coverage, below
        // waypoints and nodes — the spec's draw order.
        drawExpPoints(c)

        // Footprints trails (the crumb tracks; display name 0.9.68)
        for ((_, trail) in crumbs) {
            if (trail.size < 2) continue
            val path = Path()
            var started = false
            for (t in trail) {
                val pt = project(t.lat, t.lon) ?: continue
                if (!started) { path.moveTo(pt.first, pt.second); started = true }
                else path.lineTo(pt.first, pt.second)
            }
            c.drawPath(path, crumbP)
        }

        // waypoints (glyph per category), at the layer's opacity
        val wpA = (waypointAlpha.coerceIn(0f, 1f) * 255).toInt()
        listOf(wpGenP, wpCampP, wpWaterP, wpFuelP, wpViewP, wpHazP)
            .forEach { it.alpha = wpA }
        for (w in waypoints) {
            val pt = project(w.lat, w.lon) ?: continue
            drawWaypointGlyph(c, pt.first, pt.second, w.cat)
            // 0.9.86 (owner rule): the title sits directly above the
            // glyph, centered — and joins the plate registry.
            val wSub = if (w.cat != "GEN") w.cat else null
            val wy = staggeredY(placedPlates, pt.first,
                pt.second - 6f, w.name, wSub, centered = true)
            drawLabel(c, w.name, pt.first, wy, wSub, subDy = 26f,
                centered = true)
        }
        listOf(wpGenP, wpCampP, wpWaterP, wpFuelP, wpViewP, wpHazP)
            .forEach { it.alpha = 255 }

        // accuracy circle under the node pins (minimap, fuzzed fixes) —
        // every layer: on tiles the circle is the claim, not the pin.
        val aLa = accLat; val aLo = accLon
        if (showPrecisionCircles && aLa != null && aLo != null && accRadiusM > 0) {
            project(aLa, aLo)?.let { pt ->
                val rPx = (accRadiusM / metersPerPx).toFloat()
                val fill = Paint().apply {
                    color = MainActivity.AMBER; alpha = 36; style = Paint.Style.FILL
                }
                val ring = Paint().apply {
                    color = MainActivity.AMBER; alpha = 130
                    style = Paint.Style.STROKE; strokeWidth = 2f
                }
                c.drawCircle(pt.first, pt.second, rPx, fill)
                c.drawCircle(pt.first, pt.second, rPx, ring)
            }
        }

        // mesh nodes — a fuzzed position (precision under 32 bits)
        // gets its uncertainty circle when precision circles are on:
        // the pin is the center of the cell the node claims, and the
        // circle is that cell (the console ladder: 14 bits ≈ 1 mi).
        // 0.9.68: this frame's YOU point (the own-position pass
        // below draws it) and the plates placed so far — the self
        // skip and the collision staggering both read them.
        val youPt = ownLat?.let { la -> ownLon?.let { lo -> project(la, lo) } }
        nodeHitRects.clear()
        for (n in nodes) {
            val la = n.lat ?: continue; val lo = n.lon ?: continue
            val pt = project(la, lo) ?: continue
            val bits = n.precisionBits
            if (showPrecisionCircles && bits != null && bits in 1..31) {
                val cellM = (360.0 / (1 shl bits)) * 111320.0 *
                    (1.0 + cos(Math.toRadians(la))) / 2.0
                val rPx = (cellM / 2.0 / metersPerPx).toFloat()
                if (rPx > 14f) {
                    val fill = Paint().apply {
                        color = MainActivity.AMBER; alpha = 30
                        style = Paint.Style.FILL
                    }
                    val ring = Paint().apply {
                        color = MainActivity.AMBER; alpha = 110
                        style = Paint.Style.STROKE; strokeWidth = 2f
                    }
                    c.drawCircle(pt.first, pt.second, rPx, fill)
                    c.drawCircle(pt.first, pt.second, rPx, ring)
                }
            }
            // 0.9.68: the self node never double-draws — when YOU
            // is on the map, YOU is this node's marker (its pin and
            // plate are skipped; its precision circle above still
            // draws, and the node itself stays in [nodes]). When
            // YOU is absent (position sharing off), the self pin
            // draws as it always has, so the radio never vanishes
            // from its own map.
            val selfUnderYou = selfNum != 0L && n.id == selfNum && youPt != null
            if (!selfUnderYou) {
                c.drawCircle(pt.first, pt.second, 12f, nodeP)
                // 0.9.17: the focus node (arrived via a coordinate link)
                // gets an amber highlight ring around its pin.
                if (focusNum != 0L && n.id == focusNum) {
                    val ring = Paint().apply {
                        color = MainActivity.AMBER
                        style = Paint.Style.STROKE; strokeWidth = 3f
                    }
                    c.drawCircle(pt.first, pt.second, 19f, ring)
                }
                val lblText = nodeLabel?.invoke(n) ?: n.displayName()
                val lblSub = n.snr?.let { "%.0f dB".format(it) }
                val ly = staggeredY(placedPlates, pt.first,
                    pt.second - 6f, lblText, lblSub, centered = true)
                drawLabel(c, lblText, pt.first, ly, lblSub,
                    backing = nodeBadge?.invoke(n), centered = true)
                // 0.9.86: the pin and its plate are the node's tap
                // target (opens the node's page).
                nodeHitRects.add(n.id to RectF(pt.first - 30f,
                    pt.second - 30f, pt.first + 30f, pt.second + 30f))
                nodeHitRects.add(n.id to plateRect(pt.first, ly,
                    lblText, lblSub, centered = true))
            }
        }

        // own position
        ownLat?.let { la -> ownLon?.let { lo ->
            project(la, lo)?.let { pt ->
                c.drawCircle(pt.first, pt.second, 26f, ownP.apply { alpha = 60 })
                c.drawCircle(pt.first, pt.second, 12f, ownP.apply { alpha = 255 })
                val ly = staggeredY(placedPlates, pt.first,
                    pt.second - 6f, "YOU", null, centered = true)
                // 0.9.86: YOU gets a plate like every other label —
                // bare amber text vanished on the amber fence plate.
                drawLabel(c, "YOU", pt.first, ly,
                    backing = Pair(MainActivity.AMBER, Color.BLACK),
                    centered = true)
                if (selfNum != 0L) {
                    nodeHitRects.add(selfNum to RectF(pt.first - 30f,
                        pt.second - 30f, pt.first + 30f, pt.second + 30f))
                    nodeHitRects.add(selfNum to plateRect(pt.first, ly,
                        "YOU", null, centered = true))
                }
            }
        } }

        // hazard pins (diamonds; color = severity; expired ones skipped)
        val hzA = (hazardAlpha.coerceIn(0f, 1f) * 255).toInt()
        listOf(hazP1, hazP2, hazP3).forEach { it.alpha = hzA }
        val now = System.currentTimeMillis()
        for (h in hazards) {
            if (h.expired(now)) continue
            val pt = project(h.lat, h.lon) ?: continue
            val s = 15f
            val dia = Path().apply {
                moveTo(pt.first, pt.second - s); lineTo(pt.first + s, pt.second)
                lineTo(pt.first, pt.second + s); lineTo(pt.first - s, pt.second); close()
            }
            val hp = when (h.sev) { 1 -> hazP1; 3 -> hazP3; else -> hazP2 }
            c.drawPath(dia, hp)
            val lbl = h.type + if (h.note.isNotBlank()) " ${h.note}" else ""
            drawLabel(c, lbl, pt.first, pt.second + 10f, gap = 20f)
        }

        // SOS alert pin (pulsing)
        sos?.let { s ->
            if (s.lat != null && s.lon != null) {
                project(s.lat, s.lon)?.let { pt ->
                    val pulse = 18f + 10f * abs(sin(System.currentTimeMillis() / 300.0)).toFloat()
                    c.drawCircle(pt.first, pt.second, pulse, sosP.apply { alpha = 120 })
                    c.drawCircle(pt.first, pt.second, 14f, sosP.apply { alpha = 255 })
                    drawLabel(c, "SOS ${s.from}", pt.first, pt.second, gap = 20f)
                }
            }
            postInvalidateDelayed(350)
        }

        // trail-assist pin (pulsing)
        assist?.let { a ->
            if (a.lat != null && a.lon != null) {
                project(a.lat, a.lon)?.let { pt ->
                    val pulse = 16f + 8f * abs(sin(System.currentTimeMillis() / 350.0)).toFloat()
                    c.drawCircle(pt.first, pt.second, pulse, assistP.apply { alpha = 120 })
                    c.drawCircle(pt.first, pt.second, 12f, assistP.apply { alpha = 255 })
                    drawLabel(c, "ASSIST ${a.from}", pt.first, pt.second, gap = 20f)
                }
            }
            postInvalidateDelayed(400)
        }

        // overdue pin (pulsing)
        overdue?.let { o ->
            if (o.lat != null && o.lon != null) {
                project(o.lat, o.lon)?.let { pt ->
                    val pulse = 16f + 8f * abs(sin(System.currentTimeMillis() / 350.0)).toFloat()
                    c.drawCircle(pt.first, pt.second, pulse, overdueP.apply { alpha = 120 })
                    c.drawCircle(pt.first, pt.second, 12f, overdueP.apply { alpha = 255 })
                    drawLabel(c, "OVERDUE ${o.handle.ifBlank { o.from }}", pt.first, pt.second, gap = 20f)
                }
            }
            postInvalidateDelayed(400)
        }

        listOf(hazP1, hazP2, hazP3).forEach { it.alpha = 255 }

        // tile attribution (license requirement) + dual scale bar
        if (tileLayerActive) {
            var attr = Tiles.attribution(tileLayer())
            if (radarOn) attr += " · " + Tiles.attribution(Tiles.LAYER_RADAR)
            c.drawText(attr, width - subP.measureText(attr) - 12f, height - 24f, subP)
        }
        // Scale bar, bottom-left (0.9.14 dual bar → 0.9.56 single
        // bar in the user's unit system, per the Display & Units
        // setting the host mirrors into [unitsImperial] — the map
        // speaks one unit system, like the rest of the app).
        val sy = height - 44f
        if (unitsImperial) {
            val targetMi = 120 * metersPerPx / 1609.34
            val niceMi = listOf(0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 20.0, 50.0, 100.0)
                .lastOrNull { it <= targetMi } ?: 0.1
            val miPx = (niceMi * 1609.34 / metersPerPx).toFloat()
            c.drawLine(40f, sy, 40f + miPx, sy, labelP.apply { strokeWidth = 4f })
            labelP.strokeWidth = 0f
            c.drawText(if (niceMi < 1) "%.1f mi".format(niceMi) else "%.0f mi".format(niceMi),
                44f, sy - 10f, subP)
        } else {
            val barM = niceScale()
            val barPx = (barM / metersPerPx).toFloat()
            c.drawLine(40f, sy, 40f + barPx, sy, labelP.apply { strokeWidth = 4f })
            labelP.strokeWidth = 0f
            c.drawText(if (barM >= 1000) "%.0f km".format(barM / 1000) else "%.0f m".format(barM), 44f, sy - 10f, subP)
        }

        // Expansion layers (0.9.52): tell the host when the
        // viewport moved so it can recompute markers and stream
        // the newly visible datapack tiles in (§5.3). Posted —
        // never mutate host state mid-draw.
        if (onViewportChanged != null) {
            val r = visibleRegion()
            val sig = if (r != null)
                "${currentZoom()}:${"%.4f".format(r[0])}:${"%.4f".format(r[1])}"
                else ""
            if (sig != lastViewportSig) {
                lastViewportSig = sig
                val cb = onViewportChanged
                post { cb?.invoke() }
            }
        }
    }

    private fun niceScale(): Double {
        val target = 120 * metersPerPx
        val pow = 10.0.pow(floor(log10(target)))
        return when (val m = target / pow) {
            in 0.0..1.5 -> pow
            in 1.5..3.5 -> 2 * pow
            in 3.5..7.5 -> 5 * pow
            else -> 10 * pow
        }.also { }
    }
}
