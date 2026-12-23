package com.gentlegiant2.textureextractor

/** How far away to scan and what one shot covers there, in cm as seen on screen. */
enum class ScanMode(
    val title: String,
    val distance: Double, val nearest: Double, val farthest: Double,
    val halfWidth: Double, val halfHeight: Double,
    /** Least movement between automatic shots. */
    val step: Double,
    /** Farther than this from every other shot, a new one may not join on. */
    val reach: Double,
    /** Photos farther apart than this overlap too little for fine detail. */
    val spacing: Double,
    /** Around the middle of a sweep frame, how far the flash's reflection tells something about the surface. */
    val brush: Double,
) {
    /** The main lens. */
    NORMAL("Normal", 15.0, 12.0, 19.0, 8.1, 10.8, 2.0, 7.0, 4.5, 1.7),
    /** The ultrawide lens, which can focus much closer. */
    CLOSE("Macro", 5.0, 4.4, 6.5, 4.7, 6.2, 1.0, 4.0, 2.5, 0.7),
}

/**
 * A mode at the chosen height, in cm. Only the main lens can be held higher or lower. What a photo covers, and every
 * distance on the surface, grows with the height.
 */
class ScanSetup(val mode: ScanMode, height: Double = mode.distance) {
    companion object {
        const val LOWEST = 12
        const val HIGHEST = 200       // Far up, for big areas where the finest detail does not matter.
    }

    val distance = if (mode == ScanMode.NORMAL) height.coerceIn(LOWEST.toDouble(), HIGHEST.toDouble()) else mode.distance
    private val times = distance / mode.distance
    val nearest = mode.nearest * times
    val farthest = mode.farthest * times
    val halfWidth = mode.halfWidth * times
    val halfHeight = mode.halfHeight * times
    val step = mode.step * times
    val reach = mode.reach * times
    val spacing = mode.spacing * times
    val brush = mode.brush * times
}
