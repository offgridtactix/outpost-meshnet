package com.offgridtactix.outpost

/** Compile-only stub for the bare-JVM harness: AlprAlerts' real
 *  notification poster builds an Intent against MainActivity, a
 *  class far too large for the harness compile set. The poster is
 *  never invoked here (postFn is a capture list), so the class is
 *  never loaded — it only has to exist for the compiler. */
class MainActivity
