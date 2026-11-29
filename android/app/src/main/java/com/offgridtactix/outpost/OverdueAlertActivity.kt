package com.offgridtactix.outpost

import android.app.Activity
import android.graphics.Color
import android.graphics.Typeface
import android.media.AudioManager
import android.media.ToneGenerator
import android.os.*
import android.view.Gravity
import android.view.WindowManager
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView

/**
 * Full-screen-ish dialog shown by OverdueReceiver.
 * Stage 1: "check in now — the convoy will be notified in 10 minutes".
 * Stage 2: after the escalation fired (convoy notified, or queued if offline).
 * I'M OK disarms everything and sends an OK check-in if the radio is linked.
 */
class OverdueAlertActivity : Activity() {

    private var tone: ToneGenerator? = null
    private var handler: Handler? = null

    override fun onCreate(b: Bundle?) {
        super.onCreate(b)
        if (Build.VERSION.SDK_INT >= 27) {
            setShowWhenLocked(true)
            setTurnScreenOn(true)
        } else {
            @Suppress("DEPRECATION")
            window.addFlags(
                WindowManager.LayoutParams.FLAG_SHOW_WHEN_LOCKED or
                    WindowManager.LayoutParams.FLAG_TURN_SCREEN_ON
            )
        }
        val stage = intent.getIntExtra("stage", 1)
        val notified = intent.getBooleanExtra("notified", false)

        val lay = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setBackgroundColor(Color.parseColor("#3d1408"))
            setPadding(48, 48, 48, 48)
        }
        lay.addView(TextView(this).apply {
            text = if (stage == 1) "⚠ CHECK IN NOW" else "OVERDUE — ESCALATED"
            setTextColor(Color.parseColor("#ffb300")); textSize = 28f
            typeface = Typeface.DEFAULT_BOLD; gravity = Gravity.CENTER
            setPadding(0, 0, 0, 24)
        })
        lay.addView(TextView(this).apply {
            text = if (stage == 1)
                "You're past your return time, plus a 30 min grace period.\n\nTap I'M OK now, or your room will be notified in 10 minutes."
            else if (notified)
                "No check-in received.\n\nYour overdue notice was broadcast to your room with your last known position."
            else
                "No check-in received.\n\nNo radio link right now — the overdue notice is queued and will send the moment you reconnect."
            setTextColor(Color.parseColor("#e8e6d9")); textSize = 17f
            gravity = Gravity.CENTER; setPadding(0, 0, 0, 32)
        })
        val okBtn = Button(this).apply {
            text = "I'M OK"; textSize = 24f
            setBackgroundColor(Color.parseColor("#7CFC00")); setTextColor(Color.BLACK)
            setPadding(0, 40, 0, 40)
            setOnClickListener { imOk() }
        }
        lay.addView(okBtn, LinearLayout.LayoutParams(-1, -2))
        val disBtn = Button(this).apply {
            text = "Disarm"; textSize = 16f
            setBackgroundColor(Color.TRANSPARENT)
            setTextColor(Color.parseColor("#9a9a8a"))
            setOnClickListener { Overdue.disarm(this@OverdueAlertActivity); stopTone(); finish() }
        }
        lay.addView(disBtn, LinearLayout.LayoutParams(-1, -2).apply { topMargin = 24 })
        setContentView(lay)
        startTone()
    }

    private fun imOk() {
        Overdue.disarm(this)
        // Tell the convoy we're fine, if the link is up.
        try { BleLink.sendOvl?.invoke(Overland.buildOk(), Overdue.channel(this)) } catch (_: Exception) {}
        stopTone()
        finish()
    }

    private fun startTone() {
        stopTone()
        val t = try { ToneGenerator(AudioManager.STREAM_ALARM, 90) } catch (_: Exception) { return }
        tone = t
        val h = Handler(Looper.getMainLooper())
        handler = h
        val r = object : Runnable {
            override fun run() {
                try { t.startTone(ToneGenerator.TONE_CDMA_ALERT_CALL_GUARD, 500) } catch (_: Exception) {}
                h.postDelayed(this, 1500)
            }
        }
        h.post(r)
    }

    private fun stopTone() {
        handler?.removeCallbacksAndMessages(null); handler = null
        try { tone?.release() } catch (_: Exception) {}
        tone = null
    }

    override fun onDestroy() {
        stopTone()
        super.onDestroy()
    }
}
