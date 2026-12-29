import com.monroeworld.dirduo.pair.*
import java.io.File
import java.io.IOException
import java.net.InetSocketAddress
import java.security.KeyStore
import kotlin.system.exitProcess

/** DirDuo for Android's own client, opening this computer: PhoneClient <key store> <port> <shared folder> */
fun main(a: Array<String>) {
    val ks = KeyStore.getInstance("PKCS12").apply { File(a[0]).inputStream().use { load(it, "secret".toCharArray()) } }
    val me = Identity(ks, "me", "secret".toCharArray())
    val at = InetSocketAddress("127.0.0.1", a[1].toInt())
    val here = File(a[2])
    fun need(what: String, ok: Boolean) { println((if (ok) "ok    " else "FAIL  ") + what); if (!ok) exitProcess(1) }
    fun refused(f: () -> Unit) = try { f(); null } catch (e: IOException) { e.message ?: "" }

    val stranger = PeerFileSystem(me, Peer("0".repeat(64), "x")) { at }
    need("a phone checks who it talks to", refused { stranger.list("/") } != null)
    var code = ""
    val peer = pairWith(me, at, "Pixel 7 \uD83D\uDCF1") { _, c -> code = c; true }
    need("a phone pairs, code $code", peer != null && code.length == 6)
    val fs = PeerFileSystem(me, peer!!) { at }
    need("and sees the shared folders", fs.list("/").map { it.name } == listOf("Home"))
    val name = "/Home/Fot\u00f3 \uD83C\uDFAE #1.bin"
    val data = ByteArray(7_000_003) { (it * 31 xor (it shr 9)).toByte() }
    fs.write(name).use { it.write(data) }
    need("uploads", File(here, name.removePrefix("/Home/")).readBytes().contentEquals(data))
    need("lists", fs.list("/Home").any { it.name == name.removePrefix("/Home/") && it.size == data.size.toLong() })
    need("downloads", fs.read(name).use { it.readBytes() }.contentEquals(data))
    need("from the middle, for videos", fs.read(name, 5_000_000).use { it.readBytes() }.contentEquals(data.copyOfRange(5_000_000, data.size)))
    fs.setModified(name, 1_600_000_000_000)
    need("dates", fs.stat(name)?.modified == 1_600_000_000_000)
    fs.mkdir("/Home/New"); fs.rename(name, "/Home/New/a.bin")
    need("folders and renaming", File(here, "New/a.bin").length() == data.size.toLong() && fs.stat(name) == null)
    need("a full folder stays", refused { fs.delete("/Home/New") } != null)
    fs.delete("/Home/New/a.bin"); fs.delete("/Home/New")
    need("deleting", !File(here, "New").exists())
    need("nothing left behind: ${here.list()?.toList()}", here.list()!!.isEmpty())
    fs.close()
}
