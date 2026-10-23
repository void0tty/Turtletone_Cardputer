/**
 * Metrolist Project (C) 2026
 * Licensed under GPL-3.0 | See git history for contributors
 */

package com.metrolist.music.cardputer

import android.content.Context
import android.content.SharedPreferences
import java.net.Inet4Address
import java.net.NetworkInterface
import java.security.SecureRandom
import java.util.concurrent.ConcurrentHashMap

/** 8-digit pairing codes and the list of paired Cardputers (tokens). Lives in the app process. */
object CardputerPairing {
    private const val TTL_MS = 10 * 60 * 1000L
    private const val MAX_FAILS = 8

    private class CodeInfo(val expires: Long, var claimed: Boolean = false)

    private val codes = ConcurrentHashMap<String, CodeInfo>()
    private val fails = ConcurrentHashMap<String, MutableList<Long>>()

    @Volatile
    private var prefs: SharedPreferences? = null

    fun init(context: Context) {
        if (prefs == null) {
            prefs = context.applicationContext.getSharedPreferences("cardputer", Context.MODE_PRIVATE)
        }
    }

    private fun purge() {
        val now = System.currentTimeMillis()
        codes.entries.removeAll { it.value.expires < now }
    }

    /** Returns a fresh unique 8-digit code, or null if (very unlikely) none could be made. */
    fun createCode(context: Context): String? {
        init(context)
        purge()
        val rnd = SecureRandom()
        repeat(20) {
            val code = "%08d".format(rnd.nextInt(100_000_000))
            if (codes.putIfAbsent(code, CodeInfo(System.currentTimeMillis() + TTL_MS)) == null) return code
        }
        return null
    }

    /** "waiting", "claimed" or "none" (unknown / expired). */
    fun state(code: String): String {
        purge()
        val info = codes[code] ?: return "none"
        return if (info.claimed) "claimed" else "waiting"
    }

    /** Called by the HTTP server. Returns Pair(token, error). */
    fun claim(ip: String, code: String, name: String): Pair<String?, String?> {
        purge()
        val now = System.currentTimeMillis()
        val recent = fails.getOrPut(ip) { mutableListOf() }
        synchronized(recent) {
            recent.removeAll { now - it > TTL_MS }
            if (recent.size >= MAX_FAILS) return Pair(null, "too many tries, wait 10 min")
            val info = codes[code]
            if (info == null || info.claimed) {
                recent.add(now)
                return Pair(null, "wrong or expired code")
            }
            info.claimed = true
        }
        val bytes = ByteArray(16).also { SecureRandom().nextBytes(it) }
        val token = bytes.joinToString("") { "%02x".format(it) }
        val p = prefs ?: return Pair(null, "not ready")
        val set = (p.getStringSet("tokens", emptySet()) ?: emptySet()).toMutableSet()
        set.add(token)
        p.edit().putStringSet("tokens", set).apply()
        return Pair(token, null)
    }

    fun isAuthorized(token: String?): Boolean {
        if (token.isNullOrEmpty()) return false
        val set = prefs?.getStringSet("tokens", emptySet()) ?: return false
        return set.contains(token)
    }

    fun deviceCount(context: Context): Int {
        init(context)
        return prefs?.getStringSet("tokens", emptySet())?.size ?: 0
    }

    fun resetAll(context: Context) {
        init(context)
        codes.clear()
        prefs?.edit()?.remove("tokens")?.apply()
    }

    /** Phone's Wi-Fi / hotspot addresses, just to show the user. */
    fun localAddresses(): List<String> =
        runCatching {
            NetworkInterface.getNetworkInterfaces().toList()
                .filter { it.isUp && !it.isLoopback }
                .flatMap { it.inetAddresses.toList() }
                .filterIsInstance<Inet4Address>()
                .map { it.hostAddress.orEmpty() }
        }.getOrDefault(emptyList())
}
