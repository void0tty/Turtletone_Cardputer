/**
 * Metrolist Project (C) 2026
 * Licensed under GPL-3.0 | See git history for contributors
 */

package com.metrolist.music.cardputer

import android.content.Context
import android.media.AudioManager
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.os.Handler
import android.os.Looper
import androidx.media3.common.C
import androidx.media3.common.MediaItem
import androidx.media3.common.Player
import androidx.media3.common.Timeline
import com.metrolist.innertube.YouTube
import com.metrolist.innertube.models.AlbumItem
import com.metrolist.innertube.models.ArtistItem
import com.metrolist.innertube.models.EpisodeItem
import com.metrolist.innertube.models.PlaylistItem
import com.metrolist.innertube.models.PodcastItem
import com.metrolist.innertube.models.SongItem
import com.metrolist.innertube.models.WatchEndpoint
import com.metrolist.innertube.models.YTItem
import com.metrolist.music.db.entities.LyricsEntity
import com.metrolist.music.extensions.toMediaItem
import com.metrolist.music.models.toMediaMetadata
import com.metrolist.music.playback.MusicService
import com.metrolist.music.playback.audio.CardputerAudioBus
import com.metrolist.music.playback.queues.ListQueue
import com.metrolist.music.playback.queues.YouTubeQueue
import android.os.SystemClock
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.runBlocking
import java.time.LocalDateTime
import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.InputStream
import java.io.OutputStream
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.ServerSocket
import java.net.Socket
import java.net.URL
import java.net.URLDecoder
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.Callable
import java.util.concurrent.Executors
import java.util.concurrent.FutureTask
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock
import kotlin.math.floor

/**
 * Small HTTP server inside the app. The Cardputer ADV talks to it:
 *  - browsing/search/library use the app's own YouTube (InnerTube) code and login,
 *  - the Cardputer controls the app's real player (queue, pause, next, seek...),
 *  - state changes are pushed instantly through a long-poll (/state), so both stay in sync,
 *  - decoded audio is streamed to the Cardputer (/audio) and the phone speaker is muted meanwhile.
 */
class CardputerHub private constructor(private val service: MusicService) {
    companion object {
        const val PORT = 8787
        const val DISCOVERY_PORT = 8788

        @Volatile
        var running = false
            private set

        @Volatile
        private var instance: CardputerHub? = null

        @Synchronized
        fun startFor(service: MusicService) {
            if (instance != null) return
            instance = CardputerHub(service).also { it.start() }
            if (CardputerKeepAliveService.isEnabled(service)) CardputerKeepAliveService.start(service)
        }

        @Synchronized
        fun stop() {
            instance?.shutdown()
            instance = null
        }
    }

    private val main = Handler(Looper.getMainLooper())
    private val pool = Executors.newCachedThreadPool()
    private var server: ServerSocket? = null
    private var udp: DatagramSocket? = null

    private val rev = AtomicLong(1)
    private val lk = ReentrantLock()
    private val changed = lk.newCondition()

    private var attached: Player? = null
    private var audio: AudioClient? = null
    private var mutedByUs = false

    @Volatile
    private var lastContact = 0L
    private var lastVol = -1

    @Volatile
    private var toCardputer = true

    private val media = lru<MediaItem>(4000)
    private val tagOf: (MediaItem?) -> com.metrolist.music.models.MediaMetadata? =
        { it?.localConfiguration?.tag as? com.metrolist.music.models.MediaMetadata }
    private val thumbs = lru<String>(8000)
    private val plCache = HashMap<String, Pair<Long, List<SongItem>>>()
    private val cacheDir = File(service.cacheDir, "cardputer").apply { mkdirs() }

    private fun <T> lru(max: Int): MutableMap<String, T> =
        object : LinkedHashMap<String, T>(256, 0.75f, true) {
            override fun removeEldestEntry(eldest: MutableMap.MutableEntry<String, T>?) = size > max
        }

    // ------------------------------------------------------------------ lifecycle
    private fun start() {
        CardputerPairing.init(service)
        runCatching {
            server = ServerSocket(PORT, 50)
            running = true
            Thread({ acceptLoop() }, "cardputer-http").apply { isDaemon = true }.start()
            Thread({ discoveryLoop() }, "cardputer-udp").apply { isDaemon = true }.start()
            Thread({ attachLoop() }, "cardputer-attach").apply { isDaemon = true }.start()
        }.onFailure { running = false }
    }

    private fun shutdown() {
        running = false
        runCatching { server?.close() }
        runCatching { udp?.close() }
        audio?.close()
        main.post {
            runCatching { attached?.removeListener(listener) }
            attached = null
        }
        pool.shutdownNow()
    }

    private fun acceptLoop() {
        val s = server ?: return
        while (running) {
            val sock = try { s.accept() } catch (e: Exception) { break }
            pool.execute { handle(sock) }
        }
    }

    private fun discoveryLoop() {
        val sock = try { DatagramSocket(DISCOVERY_PORT).apply { broadcast = true } } catch (e: Exception) { return }
        udp = sock
        val buf = ByteArray(64)
        while (running) {
            try {
                val pkt = DatagramPacket(buf, buf.size)
                sock.receive(pkt)
                if (String(pkt.data, 0, pkt.length).trim() == "TURTLETONE?") {
                    val reply = "TURTLETONE!:$PORT".toByteArray()
                    sock.send(DatagramPacket(reply, reply.size, pkt.address, pkt.port))
                }
            } catch (e: Exception) {
                if (!running) break
            }
        }
    }

    // ------------------------------------------------------------------ player sync
    private val listener = object : Player.Listener {
        override fun onMediaItemTransition(mediaItem: MediaItem?, reason: Int) = bump()
        override fun onIsPlayingChanged(isPlaying: Boolean) = bump()
        override fun onPlaybackStateChanged(playbackState: Int) = bump()
        override fun onShuffleModeEnabledChanged(shuffleModeEnabled: Boolean) = bump()
        override fun onRepeatModeChanged(repeatMode: Int) = bump()
        override fun onTimelineChanged(timeline: Timeline, reason: Int) = bump()
        override fun onPositionDiscontinuity(
            oldPosition: Player.PositionInfo,
            newPosition: Player.PositionInfo,
            reason: Int,
        ) = bump()
    }

    // Volume: the Cardputer follows the phone's media volume and the other way round (same steps on both).
    private fun audioMgr(): AudioManager = service.getSystemService(Context.AUDIO_SERVICE) as AudioManager
    private fun volMax(): Int = runCatching { audioMgr().getStreamMaxVolume(AudioManager.STREAM_MUSIC) }.getOrDefault(15).coerceAtLeast(1)
    private fun volNow(): Int = runCatching { audioMgr().getStreamVolume(AudioManager.STREAM_MUSIC) }.getOrDefault(0)
    private fun setVol(v: Int) {
        runCatching { audioMgr().setStreamVolume(AudioManager.STREAM_MUSIC, v.coerceIn(0, volMax()), 0) }
    }

    private fun bump() {
        rev.incrementAndGet()
        lk.withLock { changed.signalAll() }
    }

    /** The service can swap its ExoPlayer; keep our listener on the current one. */
    private fun attachLoop() {
        while (running) {
            main.post {
                runCatching {
                    val p = service.player
                    if (p !== attached) {
                        attached?.removeListener(listener)
                        p.addListener(listener)
                        attached = p
                        bump()
                    }
                }
            }
            val vn = volNow()
            if (vn != lastVol) { lastVol = vn; bump() } // phone volume keys: tell the Cardputer
            val a = audio
            if (a != null && SystemClock.elapsedRealtime() - lastContact > 12_000) a.close() // Cardputer vanished: unmute phone
            try { Thread.sleep(1000) } catch (e: InterruptedException) { return }
        }
    }

    private fun <T> onMain(block: () -> T): T {
        if (Looper.myLooper() == Looper.getMainLooper()) return block()
        val task = FutureTask(Callable { block() })
        main.post(task)
        return task.get(4, TimeUnit.SECONDS)
    }

    private fun waitForChange(clientRev: Long) {
        var nanos = TimeUnit.SECONDS.toNanos(6)
        lk.withLock {
            while (rev.get() == clientRev && nanos > 0 && running) nanos = changed.awaitNanos(nanos)
        }
    }

    private fun stateJson(): JSONObject = onMain {
        val p = service.player
        val item = p.currentMediaItem
        val md = item?.mediaMetadata
        val tag = item?.localConfiguration?.tag as? com.metrolist.music.models.MediaMetadata
        val durMs = p.duration.takeIf { it != C.TIME_UNSET && it > 0 } ?: ((tag?.duration ?: 0) * 1000L)
        JSONObject()
            .put("rev", rev.get())
            .put("n", p.mediaItemCount)
            .put("qi", p.currentMediaItemIndex)
            .put("id", item?.mediaId.orEmpty())
            .put("t", md?.title?.toString().orEmpty())
            .put("u", md?.artist?.toString().orEmpty())
            .put("h", thumbKey(md?.artworkUri?.toString()))
            .put("d", (durMs / 1000).toInt())
            .put("pos", p.currentPosition)
            .put("play", p.isPlaying || (p.playWhenReady && p.playbackState == Player.STATE_BUFFERING))
            .put("shuf", p.shuffleModeEnabled)
            .put("rep", when (p.repeatMode) { Player.REPEAT_MODE_ALL -> 1; Player.REPEAT_MODE_ONE -> 2; else -> 0 })
            .put("audio", audio != null)
            .put("out", if (toCardputer) "c" else "p")
            .put("vl", volNow())
            .put("vm", volMax())
    }

    private fun queueJson(): JSONObject = onMain {
        val p = service.player
        val items = JSONArray()
        val cur = p.currentMediaItemIndex
        val from = maxOf(0, cur - 5)
        val to = minOf(p.mediaItemCount, from + 80)
        for (i in from until to) {
            val mi = p.getMediaItemAt(i)
            val tag = mi.localConfiguration?.tag as? com.metrolist.music.models.MediaMetadata
            items.put(
                obj("s", mi.mediaId, mi.mediaMetadata.title?.toString().orEmpty(),
                    mi.mediaMetadata.artist?.toString().orEmpty(),
                    thumbKey(mi.mediaMetadata.artworkUri?.toString()), tag?.duration ?: 0)
                    .put("x", i)
            )
        }
        JSONObject().put("title", "Queue").put("items", items).put("cur", cur)
    }

    private fun command(c: String, v: Long, q: Map<String, String>) {
        onMain {
            val p = service.player
            when (c) {
                "toggle" -> if (p.isPlaying || p.playWhenReady) p.pause() else { p.prepare(); p.play() }
                "pause" -> p.pause()
                "play" -> { p.prepare(); p.play() }
                "next" -> p.seekToNext()
                "prev" -> p.seekToPrevious()
                "seek" -> p.seekTo(v.coerceAtLeast(0))
                "shuffle" -> p.shuffleModeEnabled = !p.shuffleModeEnabled
                "repeat" -> p.repeatMode = when (p.repeatMode) {
                    Player.REPEAT_MODE_OFF -> Player.REPEAT_MODE_ALL
                    Player.REPEAT_MODE_ALL -> Player.REPEAT_MODE_ONE
                    else -> Player.REPEAT_MODE_OFF
                }
                "playidx" -> { p.seekTo(v.toInt(), 0L); p.play() }
                "playq" -> {
                    val ids = q["ids"].orEmpty().split(",").filter { it.isNotEmpty() }
                    val start = ids.getOrNull((q["i"] ?: "0").toIntOrNull() ?: 0)
                    val items = ids.mapNotNull { id -> synchronized(media) { media[id] } }
                    if (items.isNotEmpty()) {
                        val idx = items.indexOfFirst { it.mediaId == start }.coerceAtLeast(0)
                        service.playQueue(ListQueue("Cardputer", items, idx))
                    }
                }
                "addq" -> {
                    val item = synchronized(media) { media[q["id"].orEmpty()] }
                    if (item != null) {
                        if (p.mediaItemCount == 0) service.playQueue(ListQueue("Cardputer", listOf(item), 0))
                        else if (q["next"] == "1") p.addMediaItem(p.currentMediaItemIndex + 1, item)
                        else p.addMediaItem(item)
                    }
                }
                "output" -> {
                    toCardputer = q["v"] != "phone"
                    if (audio != null) {
                        if (toCardputer && !service.isMuted.value) { service.setMuted(true); mutedByUs = true }
                        if (!toCardputer && mutedByUs) { service.setMuted(false); mutedByUs = false }
                    }
                    bump()
                }
                "vol" -> { setVol(v.toInt()); lastVol = volNow(); bump() }
                "bye" -> audio?.close()
                "radio" -> {
                    val md = tagOf(synchronized(media) { media[q["id"].orEmpty()] })
                    if (md != null) service.playQueue(YouTubeQueue.radio(md))
                }
            }
            Unit
        }
    }

    // ------------------------------------------------------------------ JSON helpers
    private fun thumbKey(url: String?): String {
        if (url.isNullOrEmpty()) return ""
        val key = Integer.toHexString(url.hashCode()) + Integer.toHexString(url.length)
        synchronized(thumbs) { thumbs[key] = url }
        return key
    }

    private fun obj(k: String, id: String, t: String, u: String, h: String, d: Int) =
        JSONObject().put("i", id).put("k", k).put("t", t.take(70)).put("u", u.take(44)).put("h", h).put("d", d)

    private fun header(t: String) = obj("H", "", t, "", "", 0)

    private fun dbSong(s: com.metrolist.music.db.entities.Song): JSONObject {
        synchronized(media) { media[s.song.id] = s.toMediaItem() }
        return obj("s", s.song.id, s.song.title, s.artists.joinToString { it.name },
            thumbKey(s.song.thumbnailUrl), s.song.duration.coerceAtLeast(0))
    }

    private fun item(y: YTItem): JSONObject? =
        when (y) {
            is SongItem -> {
                synchronized(media) { media[y.id] = y.toMediaItem() }
                obj("s", y.id, y.title, y.artists.joinToString { it.name }, thumbKey(y.thumbnail), y.duration ?: 0)
            }
            is AlbumItem -> obj("a", y.browseId, y.title, y.artists?.joinToString { it.name }.orEmpty(), thumbKey(y.thumbnail), 0)
            is ArtistItem -> obj("r", y.id, y.title, "", thumbKey(y.thumbnail), 0)
            is PlaylistItem -> obj("p", y.id.removePrefix("VL"), y.title, y.author?.name.orEmpty(), thumbKey(y.thumbnail), 0)
            is PodcastItem -> obj("q", y.id, y.title, y.author?.name.orEmpty(), thumbKey(y.thumbnail), 0)
            is EpisodeItem -> {
                synchronized(media) { media[y.id] = y.toMediaMetadata().toMediaItem() }
                obj("s", y.id, y.title, y.author?.name ?: y.podcast?.name.orEmpty(), thumbKey(y.thumbnail), y.duration ?: 0)
            }
            else -> null
        }

    private fun page(title: String, items: List<JSONObject>, next: Int = -1) =
        JSONObject().put("title", title).put("items", JSONArray(items)).put("n", next)

    private fun yt(items: List<YTItem>, limit: Int = 100) = items.take(limit).mapNotNull { item(it) }

    // ------------------------------------------------------------------ data endpoints
    private fun section(title: String, items: List<JSONObject>): List<JSONObject> =
        if (items.isEmpty()) emptyList() else listOf(header(title)) + items.take(12)

    /** Quick picks, speed dial, recent, trending, then YouTube's own "music for me" shelves. */
    private fun home(): JSONObject {
        val db = service.database
        val parts: List<List<JSONObject>> = runBlocking {
            coroutineScope {
                listOf(
                    async {
                        runCatching { section("Quick picks", db.quickPicks().first().take(12).map { dbSong(it) }) }.getOrDefault(emptyList())
                    },
                    async {
                        runCatching {
                            section("Speed dial", db.mostPlayedSongs(LocalDateTime.now().minusYears(1), limit = 12).first().map { dbSong(it) })
                        }.getOrDefault(emptyList())
                    },
                    async {
                        runCatching {
                            val h = YouTube.musicHistory().getOrThrow().sections.orEmpty().firstOrNull()
                            section("Recent", yt(h?.songs.orEmpty(), 12))
                        }.getOrDefault(emptyList())
                    },
                    async {
                        runCatching {
                            val c = YouTube.getChartsPage().getOrThrow().sections.firstOrNull()
                            section("Trending", yt(c?.items.orEmpty(), 12))
                        }.getOrDefault(emptyList())
                    },
                    async {
                        runCatching {
                            YouTube.home().getOrThrow().sections.take(4).flatMap { sec -> section("Music for me: " + sec.title, yt(sec.items, 12)) }
                        }.getOrDefault(emptyList())
                    },
                ).awaitAll()
            }
        }
        return page("Home", parts.flatten())
    }


    // ------------------------------------------------------------------ Home shelves like the app's Home screen
    // Additive: the original home() above stays as the fallback if anything here fails.
    private class HSec(val title: String, val items: List<JSONObject>)

    private class HParts(
        val pinned: List<JSONObject>,
        val quick: List<JSONObject>,
        val keep: List<JSONObject>,
        val forgotten: List<JSONObject>,
        val mixes: List<JSONObject>,
        val yt: List<Pair<String, List<JSONObject>>>,
    )

    private val homeLock = Any()
    private var homeSecs: List<HSec> = emptyList()
    private var homeGen = 0
    private var homeAt = 0L

    private fun homeBuild(): List<HSec> {
        val db = service.database
        val from2w = LocalDateTime.now().minusWeeks(2)
        val p: HParts = runBlocking {
            coroutineScope {
                val dPinned = async {
                    runCatching { db.speedDialDao.getAll().first().mapNotNull { item(it.toYTItem()) } }.getOrDefault(emptyList<JSONObject>())
                }
                val dQuick = async {
                    runCatching { db.quickPicks().first().take(20).map { dbSong(it) } }.getOrDefault(emptyList<JSONObject>())
                }
                val dKeep = async {
                    runCatching {
                        val songs = db.mostPlayedSongs(fromTimeStamp = from2w, limit = 15, offset = 5, toTimeStamp = LocalDateTime.now()).first()
                            .shuffled().take(10).map { dbSong(it) }
                        val albums = db.mostPlayedAlbums(from2w, limit = 8, offset = 2).first()
                            .filter { it.album.thumbnailUrl != null }.shuffled().take(5)
                            .map { obj("a", it.id, it.title, it.artists.joinToString { a -> a.name }, thumbKey(it.thumbnailUrl), 0) }
                        val artists = db.mostPlayedArtists(from2w).first()
                            .filter { it.artist.isYouTubeArtist && it.artist.thumbnailUrl != null }.shuffled().take(5)
                            .map { obj("r", it.id, it.title, "", thumbKey(it.thumbnailUrl), 0) }
                        (songs + albums + artists).shuffled()
                    }.getOrDefault(emptyList<JSONObject>())
                }
                val dForgotten = async {
                    runCatching { db.forgottenFavorites().first().shuffled().take(20).map { dbSong(it) } }.getOrDefault(emptyList<JSONObject>())
                }
                val dMixes = async {
                    runCatching {
                        if (YouTube.cookie == null) emptyList<JSONObject>()
                        else YouTube.library("FEmusic_liked_playlists").getOrThrow().items
                            .filterIsInstance<PlaylistItem>().filterNot { it.id == "SE" }.take(20).mapNotNull { item(it) }
                    }.getOrDefault(emptyList<JSONObject>())
                }
                val dYt = async {
                    runCatching {
                        val out = mutableListOf<Pair<String, List<JSONObject>>>()
                        var hp = YouTube.home().getOrThrow()
                        var n = 0
                        while (true) {
                            for (sec in hp.sections) {
                                val its = yt(sec.items, 20)
                                if (its.isEmpty()) continue
                                val label = sec.label?.trim().orEmpty()
                                val title = if (label.isEmpty()) sec.title else label.lowercase().replaceFirstChar { c -> c.uppercase() } + " " + sec.title
                                out.add(Pair(title, its))
                            }
                            val c = hp.continuation
                            if (c == null || n >= 3) break
                            hp = YouTube.home(continuation = c).getOrNull() ?: break
                            n++
                        }
                        out.toList()
                    }.getOrDefault(emptyList<Pair<String, List<JSONObject>>>())
                }
                HParts(dPinned.await(), dQuick.await(), dKeep.await(), dForgotten.await(), dMixes.await(), dYt.await())
            }
        }
        val out = mutableListOf<HSec>()
        fun add(title: String, items: List<JSONObject>, limit: Int) {
            val d = items.distinctBy { it.optString("i") }.take(limit)
            if (d.isNotEmpty()) out.add(HSec(title, d))
        }
        add("Speed dial", p.pinned + p.keep + p.quick + p.yt.flatMap { it.second }, 27)
        add("Quick picks", p.quick, 20)
        add("Keep listening", p.keep, 20)
        add("Mixes", p.mixes, 20)
        add("Forgotten favorites", p.forgotten, 20)
        for (y in p.yt) add(y.first, y.second, 20)
        return out
    }

    /** Headers of all shelves + the first two shelves; the rest comes shelf by shelf from /homesec. */
    private fun homeJson(force: Boolean): JSONObject =
        synchronized(homeLock) {
            val now = SystemClock.elapsedRealtime()
            if (force || homeSecs.isEmpty() || now - homeAt > 150_000) {
                val built = runCatching { homeBuild() }.getOrDefault(emptyList())
                if (built.isNotEmpty()) {
                    homeSecs = built
                    homeGen++
                    homeAt = now
                } else if (homeSecs.isNotEmpty()) homeAt = now - 90_000 // keep the old Home, try again in a minute
            }
            val secs = homeSecs
            if (secs.isEmpty()) return@synchronized home() // the original Home
            val out = mutableListOf<JSONObject>()
            secs.forEachIndexed { i, sec ->
                out.add(obj("H", "$homeGen:$i", sec.title, "", "", sec.items.size))
                if (i < 2) out.addAll(sec.items)
            }
            page("Home", out)
        }

    private fun homeSec(q: Map<String, String>): JSONObject =
        synchronized(homeLock) {
            val g = (q["g"] ?: "").toIntOrNull()
            val i = (q["i"] ?: "").toIntOrNull()
            val sec = if (g == homeGen && i != null) homeSecs.getOrNull(i) else null
            if (sec == null) JSONObject().put("err", "stale") else page(sec.title, sec.items)
        }

    private fun podcast(q: Map<String, String>): JSONObject {
        val pg = runBlocking { YouTube.podcast(q["id"].orEmpty()) }.getOrThrow()
        return page(pg.podcast.title, yt(pg.episodes, 100))
    }

    private fun search(q: Map<String, String>): JSONObject {
        val filter = when (q["f"]) {
            "albums" -> YouTube.SearchFilter.FILTER_ALBUM
            "artists" -> YouTube.SearchFilter.FILTER_ARTIST
            "playlists" -> YouTube.SearchFilter.FILTER_FEATURED_PLAYLIST
            "videos" -> YouTube.SearchFilter.FILTER_VIDEO
            else -> YouTube.SearchFilter.FILTER_SONG
        }
        val res = runBlocking { YouTube.search(q["q"].orEmpty(), filter) }.getOrThrow()
        return page("Search", yt(res.items, 30))
    }

    private fun playlist(q: Map<String, String>): JSONObject {
        val id = q["id"].orEmpty().removePrefix("VL")
        val off = (q["o"] ?: "0").toIntOrNull() ?: 0
        val now = System.currentTimeMillis()
        val cached = synchronized(plCache) { plCache[id]?.takeIf { now - it.first < 300_000 } }
        val list = cached?.second ?: runBlocking { YouTube.playlist(id) }.getOrThrow().songs
            .also { synchronized(plCache) { plCache[id] = Pair(now, it) } }
        val slice = list.drop(off).take(25)
        val more = off + 25 < list.size
        return page(if (id == "LM") "Liked songs" else "Playlist", yt(slice), if (more) off + 25 else -1)
    }

    private fun album(q: Map<String, String>): JSONObject {
        val a = runBlocking { YouTube.album(q["id"].orEmpty()) }.getOrThrow()
        val songs = a.songs.map { s ->
            // album tracks often have no thumbnail of their own: use the cover
            if (s.thumbnail.isBlank()) s.copy(thumbnail = a.album.thumbnail) else s
        }
        return page(a.album.title, yt(songs))
    }

    private fun artist(q: Map<String, String>): JSONObject {
        val a = runBlocking { YouTube.artist(q["id"].orEmpty()) }.getOrThrow()
        val out = mutableListOf<JSONObject>()
        for (s in a.sections) {
            val part = yt(s.items, 10)
            if (part.isNotEmpty()) { out.add(header(s.title)); out.addAll(part) }
        }
        return page(a.artist.title, out)
    }

    private fun library(browseId: String, title: String): JSONObject =
        page(title, yt(runBlocking { YouTube.library(browseId) }.getOrThrow().items, 100))

    private fun charts(): JSONObject {
        val out = mutableListOf<JSONObject>()
        for (s in runBlocking { YouTube.getChartsPage() }.getOrThrow().sections) {
            val part = yt(s.items, 12)
            if (part.isNotEmpty()) { out.add(header(s.title)); out.addAll(part) }
        }
        return page("Charts", out)
    }

    private fun explore(): JSONObject {
        val e = runBlocking { YouTube.explore() }.getOrThrow()
        val out = mutableListOf<JSONObject>()
        if (e.newReleaseAlbums.isNotEmpty()) { out.add(header("New releases")); out.addAll(yt(e.newReleaseAlbums, 20)) }
        return page("New releases", out)
    }

    private val moodTokens = lru<Pair<String, String?>>(200)

    private fun moods(): JSONObject {
        val e = runBlocking { YouTube.explore() }.getOrThrow()
        val out = e.moodAndGenres.take(30).map {
            val tok = Integer.toHexString((it.endpoint.browseId + it.endpoint.params).hashCode())
            synchronized(moodTokens) { moodTokens[tok] = Pair(it.endpoint.browseId, it.endpoint.params) }
            obj("e", "/mood?t=$tok", it.title, "", "", 0).put("c", it.stripeColor and 0xFFFFFFL)
        }
        return page("Moods & Genres", out)
    }

    private fun mood(q: Map<String, String>): JSONObject {
        val tok = synchronized(moodTokens) { moodTokens[q["t"].orEmpty()] }
        val r = runBlocking { YouTube.browse(tok?.first ?: q["b"].orEmpty(), tok?.second ?: q["p"]) }.getOrThrow()
        val out = mutableListOf<JSONObject>()
        for (s in r.items) {
            val part = yt(s.items, 12)
            val sectionTitle = s.title
            if (part.isNotEmpty()) { if (!sectionTitle.isNullOrBlank()) out.add(header(sectionTitle)); out.addAll(part) }
        }
        return page(r.title ?: "Mood", out)
    }

    private fun history(): JSONObject {
        val out = mutableListOf<JSONObject>()
        for (s in runBlocking { YouTube.musicHistory() }.getOrThrow().sections.orEmpty()) {
            val part = yt(s.songs, 20)
            if (part.isNotEmpty()) { out.add(header(s.title)); out.addAll(part) }
        }
        return page("History", out)
    }

    private val tsRegex = Regex("\\[(\\d+):(\\d+)(?:[.:](\\d+))?]")
    private val wordTag = Regex("<\\d+:\\d+(?:[.:]\\d+)?>")

    private fun lyrics(q: Map<String, String>): JSONObject {
        val id = q["id"].orEmpty()
        val md = tagOf(synchronized(media) { media[id] })
            ?: onMain { service.player.currentMediaItem?.localConfiguration?.tag as? com.metrolist.music.models.MediaMetadata }
            ?: return JSONObject().put("none", 1)
        val text = runBlocking { service.lyricsHelper.getLyrics(md) }.lyrics
        if (text.isBlank() || text == LyricsEntity.LYRICS_NOT_FOUND) return JSONObject().put("none", 1)
        val timed = mutableListOf<Pair<Long, String>>()
        val plain = mutableListOf<String>()
        for (raw in text.lines()) {
            val stamps = tsRegex.findAll(raw).toList()
            val words = raw.replace(tsRegex, "").replace(wordTag, "").trim()
            if (words.isEmpty()) continue
            if (stamps.isEmpty()) { plain.add(words); continue }
            for (m in stamps) {
                val min = m.groupValues[1].toLong()
                val sec = m.groupValues[2].toLong()
                val frac = m.groupValues[3].padEnd(3, '0').take(3).toLongOrNull() ?: 0L
                timed.add(Pair(min * 60_000 + sec * 1000 + frac, words))
            }
        }
        val arr = JSONArray()
        if (timed.isNotEmpty()) {
            timed.sortBy { it.first }
            timed.take(200).forEach { arr.put(JSONArray().put(it.first).put(it.second.take(90))) }
            return JSONObject().put("s", 1).put("l", arr)
        }
        plain.take(200).forEach { arr.put(JSONArray().put(0).put(it.take(90))) }
        return JSONObject().put("s", 0).put("l", arr)
    }

    private fun thumbBytes(key: String, size: Int): ByteArray? {
        val file = File(cacheDir, "$key-$size.jpg")
        if (file.exists()) return file.readBytes()
        val url = synchronized(thumbs) { thumbs[key] } ?: return null
        val conn = URL(url).openConnection().apply { connectTimeout = 5000; readTimeout = 8000 }
        val raw = conn.getInputStream().use { it.readBytes() }
        val bmp = BitmapFactory.decodeByteArray(raw, 0, raw.size) ?: return null
        val s = minOf(bmp.width, bmp.height)
        val square = Bitmap.createBitmap(bmp, (bmp.width - s) / 2, (bmp.height - s) / 2, s, s)
        val scaled = Bitmap.createScaledBitmap(square, size, size, true)
        val bos = ByteArrayOutputStream()
        scaled.compress(Bitmap.CompressFormat.JPEG, 82, bos)
        val bytes = bos.toByteArray()
        runCatching { file.writeBytes(bytes) }
        return bytes
    }

    // ------------------------------------------------------------------ audio to the Cardputer
    private class AudioClient(val out: OutputStream, val outRate: Int, private val sock: Socket) {
        private class Chunk(val data: ByteArray, val rate: Int, val ch: Int)

        private val queue = LinkedBlockingQueue<Chunk>(150)

        @Volatile
        private var alive = true

        fun offer(b: ByteArray, rate: Int, ch: Int) {
            val c = Chunk(b, rate, ch)
            if (!queue.offer(c)) { queue.poll(); queue.offer(c) }
        }

        fun flush() = queue.clear()
        fun close() {
            alive = false
            runCatching { sock.close() } // a write to a switched-off Cardputer blocks forever otherwise
        }

        /** Blocks until the Cardputer disconnects. Resamples to [outRate] stereo s16le. */
        fun run() {
            var pos = 0.0
            var lastRate = 0
            var prevL = 0
            var prevR = 0
            try {
                while (alive) {
                    val c = queue.poll(300, TimeUnit.MILLISECONDS) ?: continue
                    if (c.rate != lastRate) { lastRate = c.rate; pos = 0.0; prevL = 0; prevR = 0 }
                    val frames = c.data.size / (2 * c.ch)
                    if (frames < 2) continue
                    val sb = ByteBuffer.wrap(c.data).order(ByteOrder.LITTLE_ENDIAN).asShortBuffer()
                    val step = c.rate.toDouble() / outRate
                    val buf = ByteArray((((frames - pos) / step).toInt() + 2) * 4)
                    var n = 0
                    while (true) {
                        val i0 = floor(pos).toInt()
                        if (i0 >= frames - 1) break
                        val f = pos - i0
                        val l0 = if (i0 < 0) prevL else sb.get(i0 * c.ch).toInt()
                        val r0 = if (i0 < 0) prevR else sb.get(i0 * c.ch + minOf(1, c.ch - 1)).toInt()
                        val l1 = sb.get((i0 + 1) * c.ch).toInt()
                        val r1 = sb.get((i0 + 1) * c.ch + minOf(1, c.ch - 1)).toInt()
                        val l = (l0 + (l1 - l0) * f).toInt()
                        val r = (r0 + (r1 - r0) * f).toInt()
                        buf[n++] = l.toByte(); buf[n++] = (l shr 8).toByte()
                        buf[n++] = r.toByte(); buf[n++] = (r shr 8).toByte()
                        pos += step
                    }
                    prevL = sb.get((frames - 1) * c.ch).toInt()
                    prevR = sb.get((frames - 1) * c.ch + minOf(1, c.ch - 1)).toInt()
                    pos -= frames
                    out.write(buf, 0, n)
                    out.flush()
                }
            } catch (e: Exception) {
                // Cardputer went away
            }
        }
    }

    private fun serveAudio(sock: Socket, out: OutputStream, rate: Int) {
        val client = AudioClient(out, rate, sock)
        synchronized(this) {
            audio?.close()
            audio = client
        }
        CardputerAudioBus.onPcm = { b, r, ch -> if (toCardputer) audio?.offer(b, r, ch) }
        CardputerAudioBus.onFlush = { audio?.flush() }
        main.post {
            if (toCardputer && !service.isMuted.value) { service.setMuted(true); mutedByUs = true }
        }
        bump()
        try {
            out.write("HTTP/1.0 200 OK\r\nContent-Type: application/octet-stream\r\n\r\n".toByteArray())
            out.flush()
            client.run()
        } finally {
            synchronized(this) {
                if (audio === client) {
                    audio = null
                    CardputerAudioBus.onPcm = null
                    CardputerAudioBus.onFlush = null
                    main.post {
                        if (mutedByUs) { service.setMuted(false); mutedByUs = false }
                    }
                }
            }
            bump()
        }
    }

    // ------------------------------------------------------------------ http plumbing
    private fun readLine(input: InputStream): String? {
        val sb = StringBuilder()
        while (true) {
            val b = input.read()
            if (b < 0) return if (sb.isEmpty()) null else sb.toString()
            if (b == '\n'.code) return sb.toString().trimEnd('\r')
            sb.append(b.toChar())
            if (sb.length > 8192) return null
        }
    }

    private fun parseQuery(s: String): Map<String, String> =
        s.split("&").filter { it.isNotEmpty() }.associate {
            val i = it.indexOf('=')
            if (i < 0) it to "" else
                URLDecoder.decode(it.substring(0, i), "UTF-8") to URLDecoder.decode(it.substring(i + 1), "UTF-8")
        }

    private fun send(out: OutputStream, code: Int, type: String, body: ByteArray) {
        out.write("HTTP/1.0 $code OK\r\nContent-Type: $type\r\nContent-Length: ${body.size}\r\nConnection: close\r\n\r\n".toByteArray())
        out.write(body)
        out.flush()
    }

    private fun sendJson(out: OutputStream, o: JSONObject, code: Int = 200) =
        send(out, code, "application/json; charset=utf-8", o.toString().toByteArray(Charsets.UTF_8))

    private fun handle(sock: Socket) {
        try {
            sock.soTimeout = 20000
            sock.tcpNoDelay = true
            sock.keepAlive = true
            val input = sock.getInputStream()
            val out = sock.getOutputStream()
            val reqLine = readLine(input) ?: return
            val headers = HashMap<String, String>()
            while (true) {
                val l = readLine(input) ?: break
                if (l.isEmpty()) break
                val i = l.indexOf(':')
                if (i > 0) headers[l.substring(0, i).trim().lowercase()] = l.substring(i + 1).trim()
            }
            val parts = reqLine.split(" ")
            if (parts.size < 2) return
            val path = parts[1].substringBefore('?')
            val q = parseQuery(parts[1].substringAfter('?', ""))
            val ip = sock.inetAddress?.hostAddress.orEmpty()

            try {
                if (path == "/ping") return sendJson(out, JSONObject().put("ok", 1).put("app", "turtletone"))
                if (path == "/pair/claim") {
                    val (token, err) = CardputerPairing.claim(ip, q["code"].orEmpty(), q["name"] ?: "Cardputer")
                    return sendJson(out, if (token != null) JSONObject().put("token", token).put("login", true) else JSONObject().put("err", err))
                }
                if (!CardputerPairing.isAuthorized(headers["x-tt-token"])) {
                    return sendJson(out, JSONObject().put("err", "unauthorized"), 401)
                }
                lastContact = SystemClock.elapsedRealtime()
                when (path) {
                    "/whoami" -> sendJson(out, JSONObject().put("ok", 1))
                    "/state" -> {
                        val clientRev = (q["rev"] ?: "0").toLongOrNull() ?: 0L
                        waitForChange(clientRev)
                        sendJson(out, stateJson())
                    }
                    "/queue" -> sendJson(out, queueJson())
                    "/cmd" -> {
                        command(q["c"].orEmpty(), (q["v"] ?: "0").toLongOrNull() ?: 0L, q)
                        sendJson(out, JSONObject().put("ok", 1))
                    }
                    "/home" -> sendJson(out, homeJson(q["force"] == "1"))
                    "/homesec" -> sendJson(out, homeSec(q))
                    "/podcast" -> sendJson(out, podcast(q))
                    "/search" -> sendJson(out, search(q))
                    "/playlist" -> sendJson(out, playlist(q))
                    "/album" -> sendJson(out, album(q))
                    "/artist" -> sendJson(out, artist(q))
                    "/libplaylists" -> sendJson(out, library("FEmusic_liked_playlists", "Playlists"))
                    "/libsongs" -> sendJson(out, library("FEmusic_liked_videos", "Songs"))
                    "/libalbums" -> sendJson(out, library("FEmusic_liked_albums", "Albums"))
                    "/libartists" -> sendJson(out, library("FEmusic_library_corpus_artists", "Artists"))
                    "/history" -> sendJson(out, history())
                    "/charts" -> sendJson(out, charts())
                    "/explore" -> sendJson(out, explore())
                    "/moods" -> sendJson(out, moods())
                    "/mood" -> sendJson(out, mood(q))
                    "/lyrics" -> sendJson(out, lyrics(q))
                    "/thumb" -> {
                        val bytes = thumbBytes(q["h"].orEmpty(), (q["s"] ?: "48").toIntOrNull()?.coerceIn(8, 200) ?: 48)
                        if (bytes == null) send(out, 404, "text/plain", "no thumb".toByteArray())
                        else send(out, 200, "image/jpeg", bytes)
                    }
                    "/audio" -> {
                        sock.soTimeout = 0
                        serveAudio(sock, out, (q["r"] ?: "32000").toIntOrNull() ?: 32000)
                    }
                    else -> sendJson(out, JSONObject().put("err", "not found"), 404)
                }
            } catch (e: Exception) {
                runCatching { sendJson(out, JSONObject().put("err", (e.message ?: "error").take(80)), 500) }
            }
        } catch (e: Exception) {
            // client disconnected
        } finally {
            runCatching { sock.close() }
        }
    }
}
