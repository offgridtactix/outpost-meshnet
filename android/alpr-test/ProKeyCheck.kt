import com.offgridtactix.outpost.ProKeys

fun main() {
    val key = java.io.File("/tmp/testkey.txt").readText().trim()
    var pass = 0; var fail = 0
    fun chk(name: String, cond: Boolean) {
        if (cond) { pass++; println("PASS $name") } else { fail++; println("FAIL $name") }
    }
    chk("valid key -> serial 1", ProKeys.verify(key) == 1L)
    chk("lowercase accepted", ProKeys.verify(key.lowercase()) == 1L)
    chk("no dashes accepted", ProKeys.verify(key.replace("-", "")) == 1L)
    val t1 = key.toCharArray(); t1[20] = if (t1[20] == 'A') 'B' else 'A'
    chk("tampered payload rejected", ProKeys.verify(String(t1)) == null)
    val t2 = key.toCharArray(); t2[100] = if (t2[100] == 'A') 'B' else 'A'
    chk("tampered signature rejected", ProKeys.verify(String(t2)) == null)
    chk("garbage rejected", ProKeys.verify("hello world") == null)
    chk("empty rejected", ProKeys.verify("") == null)
    println("== $pass pass, $fail fail ==")
    if (fail > 0) kotlin.system.exitProcess(1)
}
