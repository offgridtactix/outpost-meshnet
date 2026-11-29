package com.offgridtactix.outpost

import android.content.Context
import java.math.BigInteger
import java.security.MessageDigest

/** Outpost Pro license keys (0.9.74; docs/PRO-TIER-SPEC.md).
 *
 *  A key is a 70-byte value — a 6-byte payload (version 1, tier 1 =
 *  Pro, 4-byte big-endian serial) plus the 64-byte Ed25519 signature
 *  of the payload under the master key — rendered as Crockford
 *  base32 (112 chars, grouped with dashes for readability). The
 *  master PRIVATE key is never in the app, the repo, or on a server:
 *  keys are minted offline with tools/prokey.py and verified here,
 *  fully offline, against the embedded public key. A key is a bearer
 *  instrument: not tied to a person, node, or device. Revocation is
 *  by serial blocklist, baked into a future app version if a batch
 *  ever leaks (BLOCKED_SERIALS below).
 *
 *  The Ed25519 verifier is a compact RFC 8032 implementation over
 *  BigInteger (extended twisted-Edwards coordinates, a = -1). It
 *  runs once per key entry / app start and its verdict is cached —
 *  it is not on any hot path. */
object ProKeys {

    private const val PUBKEY_HEX =
        "67f7eeab5ec89594af0596cd349badec38391f6f6607cca50b2fd274222b08ac"

    /** Serials revoked by this build. Empty at launch; a leaked
     *  batch is killed by adding its serials here in a new build. */
    val BLOCKED_SERIALS: Set<Long> = emptySet()

    private const val ALPHABET = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"

    // ---- base32 (Crockford) ----

    private fun b32decode(s: String): ByteArray? {
        val t = s.uppercase().filter { it.isLetterOrDigit() }
            .replace('O', '0').replace('I', '1').replace('L', '1')
        if (t.length != 112) return null
        var acc = 0L; var bits = 0; val out = ArrayList<Byte>(70)
        for (ch in t) {
            val v = ALPHABET.indexOf(ch); if (v < 0) return null
            acc = (acc shl 5) or v.toLong(); bits += 5
            if (bits >= 8) { bits -= 8; out.add(((acc shr bits) and 0xFF).toByte()) }
        }
        return ByteArray(out.size) { out[it] }
    }

    /** Verify a key string as pasted. Returns its serial when the
     *  key is well-formed, correctly signed, Pro-tier, and not
     *  blocklisted; null otherwise. */
    fun verify(raw: String): Long? {
        val bytes = b32decode(raw) ?: return null
        if (bytes.size != 70) return null
        if (bytes[0] != 1.toByte() || bytes[1] != 1.toByte()) return null
        val serial = ((bytes[2].toLong() and 0xFF) shl 24) or
            ((bytes[3].toLong() and 0xFF) shl 16) or
            ((bytes[4].toLong() and 0xFF) shl 8) or
            (bytes[5].toLong() and 0xFF)
        if (serial in BLOCKED_SERIALS) return null
        val payload = bytes.copyOfRange(0, 6)
        val sig = bytes.copyOfRange(6, 70)
        val pub = ByteArray(32) {
            PUBKEY_HEX.substring(it * 2, it * 2 + 2).toInt(16).toByte() }
        return if (Ed25519.verify(pub, payload, sig)) serial else null
    }

    /** RFC 8032 Ed25519 verification, verify-only. */
    private object Ed25519 {
        private val P: BigInteger =
            BigInteger.ONE.shiftLeft(255).subtract(BigInteger.valueOf(19))
        private val L: BigInteger = BigInteger.ONE.shiftLeft(252).add(
            BigInteger("27742317777372353535851937790883648493"))
        private val D: BigInteger = mod(
            BigInteger.valueOf(-121665).multiply(
                BigInteger.valueOf(121666).modInverse(P)))
        private val I: BigInteger =
            BigInteger.TWO.modPow(P.subtract(BigInteger.ONE).divide(BigInteger.valueOf(4)), P)
        private val BY: BigInteger = mod(
            BigInteger.valueOf(4).multiply(BigInteger.valueOf(5).modInverse(P)))
        private val BX: BigInteger = recoverX(BY, 0)

        private fun mod(x: BigInteger): BigInteger = x.mod(P)

        private class Pt(val x: BigInteger, val y: BigInteger,
                         val z: BigInteger, val t: BigInteger)

        private val IDENTITY = Pt(BigInteger.ZERO, BigInteger.ONE,
            BigInteger.ONE, BigInteger.ZERO)
        private val BASE = Pt(BX, BY, BigInteger.ONE, mod(BX.multiply(BY)))

        /** add-2008-hwcd (unified for a = -1). */
        private fun add(p: Pt, q: Pt): Pt {
            val a = mod(p.y.subtract(p.x).multiply(q.y.subtract(q.x)))
            val b = mod(p.y.add(p.x).multiply(q.y.add(q.x)))
            val c = mod(p.t.multiply(q.t).multiply(D).multiply(BigInteger.TWO))
            val dd = mod(p.z.multiply(q.z).multiply(BigInteger.TWO))
            val e = mod(b.subtract(a)); val f = mod(dd.subtract(c))
            val g = mod(dd.add(c)); val h = mod(b.add(a))
            return Pt(mod(e.multiply(f)), mod(g.multiply(h)),
                mod(f.multiply(g)), mod(e.multiply(h)))
        }

        private fun mul(p: Pt, e: BigInteger): Pt {
            var r = IDENTITY; var q = p
            var k = e
            while (k.signum() > 0) {
                if (k.testBit(0)) r = add(r, q)
                q = add(q, q); k = k.shiftRight(1)
            }
            return r
        }

        private fun recoverX(y: BigInteger, sign: Int): BigInteger {
            val yy = mod(y.multiply(y))
            val u = mod(yy.subtract(BigInteger.ONE))
            val v = mod(D.multiply(yy).add(BigInteger.ONE))
            val v3 = mod(v.multiply(v).multiply(v))
            val v7 = mod(v3.multiply(v3).multiply(v))
            var x = mod(u.multiply(v3).multiply(
                u.multiply(v7).modPow(
                    P.subtract(BigInteger.valueOf(5)).divide(BigInteger.valueOf(8)), P)))
            val vx2 = mod(v.multiply(x).multiply(x))
            if (vx2 != u) {
                check(vx2 == mod(u.negate())) { "point not on curve" }
                x = mod(x.multiply(I))
            }
            if (x.testBit(0) != (sign == 1)) x = P.subtract(x)
            return x
        }

        private fun decodePoint(enc: ByteArray): Pt {
            require(enc.size == 32)
            val bits = StringBuilder()
            for (i in 31 downTo 0) bits.append(
                (enc[i].toInt() and 0xFF).toString(2).padStart(8, '0'))
            val s = bits.toString()
            val sign = if (s[0] == '1') 1 else 0
            val y = BigInteger(s.substring(1), 2)
            require(y < P) { "y out of range" }
            val x = recoverX(y, sign)
            return Pt(x, y, BigInteger.ONE, mod(x.multiply(y)))
        }

        private fun leInt(b: ByteArray): BigInteger {
            var v = BigInteger.ZERO
            for (i in b.indices.reversed())
                v = v.shiftLeft(8).add(BigInteger.valueOf((b[i].toLong() and 0xFF)))
            return v
        }

        fun verify(pub: ByteArray, msg: ByteArray, sig: ByteArray): Boolean {
            if (pub.size != 32 || sig.size != 64) return false
            return try {
                val a = decodePoint(pub)
                val rEnc = sig.copyOfRange(0, 32)
                val r = decodePoint(rEnc)
                val s = leInt(sig.copyOfRange(32, 64))
                if (s >= L) return false
                val h = MessageDigest.getInstance("SHA-512")
                h.update(rEnc); h.update(pub); h.update(msg)
                val k = leInt(h.digest()).mod(L)
                val left = mul(BASE, s)
                val right = add(r, mul(a, k))
                // Projective equality: X1*Z2 == X2*Z1, Y1*Z2 == Y2*Z1.
                mod(left.x.multiply(right.z)) == mod(right.x.multiply(left.z)) &&
                    mod(left.y.multiply(right.z)) == mod(right.y.multiply(left.z))
            } catch (e: Exception) {
                false
            }
        }
    }
}

/** The phone's Pro state: the entered key, kept in its own prefs
 *  file. The stored string is re-verified (cheap, cached per
 *  process) rather than trusted — a prefs file edit alone never
 *  unlocks anything the signature doesn't back. */
object ProStore {
    private const val FILE = "pro_prefs"
    private const val KEY = "key"

    private var cacheKey: String? = null
    private var cacheSerial: Long? = null

    private fun prefs(ctx: Context) =
        ctx.getSharedPreferences(FILE, Context.MODE_PRIVATE)

    /** The verified serial of the stored key, or null. */
    fun serial(ctx: Context): Long? {
        val raw = prefs(ctx).getString(KEY, null) ?: return null
        if (raw == cacheKey) return cacheSerial
        val s = ProKeys.verify(raw)
        cacheKey = raw; cacheSerial = s
        return s
    }

    fun isPro(ctx: Context): Boolean = serial(ctx) != null

    /** Try a pasted key: on success it is stored and its serial
     *  returned; on failure nothing is stored and null returns. */
    fun activate(ctx: Context, raw: String): Long? {
        val s = ProKeys.verify(raw) ?: return null
        prefs(ctx).edit().putString(KEY, raw.trim()).apply()
        cacheKey = raw.trim(); cacheSerial = s
        return s
    }

    fun deactivate(ctx: Context) {
        prefs(ctx).edit().remove(KEY).apply()
        cacheKey = null; cacheSerial = null
    }
}
