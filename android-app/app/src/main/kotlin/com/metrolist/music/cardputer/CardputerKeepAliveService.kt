/**
 * Metrolist Project (C) 2026
 * Licensed under GPL-3.0 | See git history for contributors
 */

package com.metrolist.music.cardputer

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.content.pm.ServiceInfo
import android.net.wifi.WifiManager
import android.os.Build
import android.os.IBinder
import android.os.PowerManager
import androidx.core.app.NotificationCompat
import androidx.core.content.ContextCompat
import com.metrolist.music.R
import com.metrolist.music.playback.MusicService

/**
 * Keeps the Cardputer server alive when the screen is off or the app is in the background:
 * a foreground notification, a CPU wake lock, a Wi-Fi lock, and a binding that keeps the
 * player service (which owns the server) from being stopped.
 */
class CardputerKeepAliveService : Service() {
    private var wake: PowerManager.WakeLock? = null
    private var wifi: WifiManager.WifiLock? = null
    private val conn = object : ServiceConnection {
        override fun onServiceConnected(name: ComponentName?, service: IBinder?) {}
        override fun onServiceDisconnected(name: ComponentName?) {}
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        val nm = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            nm.createNotificationChannel(
                NotificationChannel(CHANNEL, "Cardputer server", NotificationManager.IMPORTANCE_LOW)
            )
        }
        val n: Notification = NotificationCompat.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.small_icon)
            .setContentTitle("Turtletone Cardputer server")
            .setContentText("Running in the background")
            .setOngoing(true)
            .setPriority(NotificationCompat.PRIORITY_LOW)
            .build()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(ID, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK)
        } else {
            startForeground(ID, n)
        }
        runCatching {
            val pm = getSystemService(Context.POWER_SERVICE) as PowerManager
            wake = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "turtletone:cardputer").apply {
                setReferenceCounted(false)
                acquire()
            }
            val wm = applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
            @Suppress("DEPRECATION")
            wifi = wm.createWifiLock(WifiManager.WIFI_MODE_FULL_HIGH_PERF, "turtletone:cardputer").apply {
                setReferenceCounted(false)
                acquire()
            }
        }
        runCatching { bindService(Intent(this, MusicService::class.java), conn, Context.BIND_AUTO_CREATE) }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int) = START_STICKY

    override fun onDestroy() {
        runCatching { unbindService(conn) }
        runCatching { wake?.release() }
        runCatching { wifi?.release() }
        super.onDestroy()
    }

    companion object {
        private const val CHANNEL = "cardputer_server"
        private const val ID = 7787

        fun isEnabled(context: Context): Boolean =
            context.getSharedPreferences("cardputer", Context.MODE_PRIVATE).getBoolean("keepalive", true)

        fun setEnabled(context: Context, on: Boolean) {
            context.getSharedPreferences("cardputer", Context.MODE_PRIVATE).edit().putBoolean("keepalive", on).apply()
            if (on) start(context) else context.stopService(Intent(context, CardputerKeepAliveService::class.java))
        }

        fun start(context: Context) {
            runCatching {
                ContextCompat.startForegroundService(context, Intent(context, CardputerKeepAliveService::class.java))
            }
        }
    }
}
