package com.example.wifivoice

import android.Manifest
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.media.AudioManager
import android.net.wifi.WifiManager
import android.os.Build
import android.os.IBinder
import android.os.PowerManager
import androidx.core.app.NotificationCompat
import androidx.core.app.ServiceCompat
import androidx.core.content.ContextCompat

class VoiceCallService : Service() {
    private val voiceEngine = NativeVoiceEngine()
    private lateinit var audioManager: AudioManager
    private var wakeLock: PowerManager.WakeLock? = null
    private var wifiLock: WifiManager.WifiLock? = null

    override fun onCreate() {
        super.onCreate()
        audioManager = getSystemService(Context.AUDIO_SERVICE) as AudioManager
        createNotificationChannel()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> {
                stopCallAndSelf()
                return START_NOT_STICKY
            }
            ACTION_START -> {
                val hasMic = ContextCompat.checkSelfPermission(
                    this,
                    Manifest.permission.RECORD_AUDIO
                ) == PackageManager.PERMISSION_GRANTED
                if (!hasMic) {
                    stopSelf()
                    return START_NOT_STICKY
                }

                val localPort = intent.getIntExtra(EXTRA_LOCAL_PORT, 45000)
                val peerIp = intent.getStringExtra(EXTRA_PEER_IP) ?: run {
                    stopSelf()
                    return START_NOT_STICKY
                }
                val peerPort = intent.getIntExtra(EXTRA_PEER_PORT, 45000)
                val key = intent.getByteArrayExtra(EXTRA_SESSION_KEY)
                if (key == null || key.size != 32) {
                    stopSelf()
                    return START_NOT_STICKY
                }

                val fgType = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE
                } else {
                    0
                }
                ServiceCompat.startForeground(
                    this,
                    NOTIFICATION_ID,
                    buildCallNotification(peerIp),
                    fgType
                )

                acquireLocks()
                audioManager.mode = AudioManager.MODE_IN_COMMUNICATION

                val started = voiceEngine.start(
                    localPort = localPort,
                    peerIp = peerIp,
                    peerPort = peerPort,
                    sessionKey32 = key
                )
                key.fill(0)

                if (!started) {
                    stopCallAndSelf()
                }
            }
        }
        return START_NOT_STICKY
    }

    private fun acquireLocks() {
        if (wakeLock?.isHeld != true) {
            val pm = getSystemService(Context.POWER_SERVICE) as PowerManager
            wakeLock = pm.newWakeLock(
                PowerManager.PARTIAL_WAKE_LOCK,
                "WifiVoice::CallCpuLock"
            ).apply {
                setReferenceCounted(false)
                acquire(MAX_LOCK_MS)
            }
        }

        if (wifiLock?.isHeld != true) {
            val wm = applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
            val mode = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                WifiManager.WIFI_MODE_FULL_LOW_LATENCY
            } else {
                @Suppress("DEPRECATION")
                WifiManager.WIFI_MODE_FULL_HIGH_PERF
            }
            wifiLock = wm.createWifiLock(mode, "WifiVoice::CallWifiLock").apply {
                setReferenceCounted(false)
                acquire()
            }
        }
    }

    private fun releaseLocks() {
        wakeLock?.let { if (it.isHeld) it.release() }
        wakeLock = null
        wifiLock?.let { if (it.isHeld) it.release() }
        wifiLock = null
    }

    private fun stopCallAndSelf() {
        voiceEngine.stop()
        audioManager.mode = AudioManager.MODE_NORMAL
        releaseLocks()
        ServiceCompat.stopForeground(this, ServiceCompat.STOP_FOREGROUND_REMOVE)
        stopSelf()
    }

    private fun buildCallNotification(peerIp: String): Notification {
        val openIntent = PendingIntent.getActivity(
            this,
            0,
            Intent(this, CallActivity::class.java).apply {
                flags = Intent.FLAG_ACTIVITY_SINGLE_TOP
            },
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )

        val hangupIntent = PendingIntent.getService(
            this,
            1,
            Intent(this, VoiceCallService::class.java).apply { action = ACTION_STOP },
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )

        return NotificationCompat.Builder(this, CHANNEL_ID)
            .setSmallIcon(android.R.drawable.ic_btn_speak_now)
            .setContentTitle("Llamada Wi-Fi activa")
            .setContentText("Conectado con $peerIp")
            .setOngoing(true)
            .setCategory(NotificationCompat.CATEGORY_CALL)
            .setPriority(NotificationCompat.PRIORITY_HIGH)
            .setContentIntent(openIntent)
            .addAction(android.R.drawable.ic_menu_close_clear_cancel, "Colgar", hangupIntent)
            .build()
    }

    private fun createNotificationChannel() {
        val channel = NotificationChannel(
            CHANNEL_ID,
            "Llamadas Wi-Fi",
            NotificationManager.IMPORTANCE_LOW
        ).apply {
            description = "Mantiene activa la llamada de voz por Wi-Fi"
            setSound(null, null)
        }
        val nm = getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(channel)
    }

    override fun onDestroy() {
        voiceEngine.stop()
        audioManager.mode = AudioManager.MODE_NORMAL
        releaseLocks()
        super.onDestroy()
    }

    override fun onBind(intent: Intent?): IBinder? = null

    companion object {
        private const val CHANNEL_ID = "wifi_voice_call_channel"
        private const val NOTIFICATION_ID = 1001
        private const val MAX_LOCK_MS = 4 * 60 * 60 * 1000L // 4 horas

        const val ACTION_START = "com.example.wifivoice.action.START"
        const val ACTION_STOP = "com.example.wifivoice.action.STOP"

        const val EXTRA_LOCAL_PORT = "extra_local_port"
        const val EXTRA_PEER_IP = "extra_peer_ip"
        const val EXTRA_PEER_PORT = "extra_peer_port"
        const val EXTRA_SESSION_KEY = "extra_session_key"

        fun start(
            context: Context,
            localPort: Int,
            peerIp: String,
            peerPort: Int,
            sessionKey32: ByteArray
        ) {
            val intent = Intent(context, VoiceCallService::class.java).apply {
                action = ACTION_START
                putExtra(EXTRA_LOCAL_PORT, localPort)
                putExtra(EXTRA_PEER_IP, peerIp)
                putExtra(EXTRA_PEER_PORT, peerPort)
                putExtra(EXTRA_SESSION_KEY, sessionKey32.copyOf())
            }
            ContextCompat.startForegroundService(context, intent)
        }

        fun stop(context: Context) {
            val intent = Intent(context, VoiceCallService::class.java).apply {
                action = ACTION_STOP
            }
            context.startService(intent)
        }
    }
}
