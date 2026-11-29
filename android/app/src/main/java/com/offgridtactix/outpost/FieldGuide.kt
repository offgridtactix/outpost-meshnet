package com.offgridtactix.outpost

/**
 * Field guide content. Must match docs/field-guide.md (single source).
 * Markdown emphasis stripped for the plain-text reader; all text identical.
 */
object FieldGuide {
    data class Topic(val title: String, val body: String)

    val topics = listOf(
        Topic("Knots", """
            |Bowline — a fixed loop that won't jam. Use: rescue loop, tying off.
            |Make a loop, pass the end up through it, around the standing line, back down through the loop. Dress tight.
            |
            |Clove hitch — quick tie to a post or spar. Use: lashing, hanging a bear bag.
            |Two wraps around the post, tuck the end under the second wrap. Back up with a half hitch for critical loads.
            |
            |Taut-line hitch — adjustable loop for tensioning. Use: tent guylines.
            |Wrap around the standing line twice inside the loop, once outside. Slides to tension, holds under load.
            |
            |Figure-eight — stopper knot. Use: rope ends, climbing tie-in base.
            |Make a loop, pass the end around and back through. The figure-eight follow-through rethreads the knot for tie-ins.
        """.trimMargin()),
        Topic("Water Purification", """
            |Boil — rolling boil 1 minute (3 min above 6,500 ft). Kills everything. Uses the most fuel.
            |
            |Filter — 0.2-micron filter removes bacteria and protozoa (not viruses — fine for North American backcountry). Backflush per maker instructions.
            |
            |Chemical — unscented household bleach (5–6%): 2 drops per liter, wait 30 min. Iodine tablets per package. Neither kills Cryptosporidium reliably — filter first if that's a risk.
            |
            |Rule: clear water can still be unsafe. When in doubt, combine methods.
        """.trimMargin()),
        Topic("First Aid Basics", """
            |Field stabilization only — get real training before you need this.
            |
            |Severe bleeding — direct pressure, don't remove the dressing, add more on top. Tourniquet 2–3 inches above the wound if pressure fails; note the time.
            |
            |Sprain/fracture — immobilize in the position found. Splint with rigid material + padding. Check circulation beyond the injury.
            |
            |Hypothermia — shivering stops = emergency. Get them dry, insulate from the ground, warm drinks if conscious, skin-to-skin in a sleeping bag. Handle gently.
            |
            |Heat exhaustion — shade, cool water on skin, sip fluids with electrolytes. Confusion or hot/dry skin = heat stroke: cool aggressively, evacuate.
        """.trimMargin()),
        Topic("Finding Direction by Stars", """
            |Northern hemisphere — find the Big Dipper; the two "pointer" stars of its bowl aim at Polaris (the North Star), which sits ~1° from true north and barely moves.
            |
            |Southern hemisphere — find the Southern Cross; extend its long axis ~4.5 times to reach the south celestial pole. Drop straight down to the horizon for south.
            |
            |Moon — a crescent moon's horns point away from the sun; in the northern hemisphere the lit side faces south around midnight.
        """.trimMargin())
    )
}
